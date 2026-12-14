/* 한글의 파일 끌어놓기: 그림은 활성 문서의 커서 위치에 삽입한다.
 * hwp 78ada8aa…의 파일 드롭 슬롯(0x2dd790)은 각 경로를 문서 Open으로 보낸다.
 * 그 호출만 분기하므로 문서 열기 메뉴와 그림 넣기 대화상자의 동작은 그대로다.
 */
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DROP_OPEN_CALL = 0x2dd80e,
    CTRL_ACTIVE_WIDGET = 0x2e0e00,
    WIDGET_VIEW_SITE = 0x2d5ec0,
    VIEW_SITE_DOCUMENT = 0x2c2b20,
    INSERT_PICTURE = 0x366e80,   /* hwp의 그림 개체 생성 헬퍼 */
    SHAPE_OBJECT_PARAMS = 0x206,
    PARAM_INT = 5, PARAM_UINT = 6,
};

static uintptr_t hwp_base;
static int debug;
static int (*load_image)(const uint16_t *, void **);
static int (*image_width)(void *, unsigned *);
static int (*image_height)(void *, unsigned *);
static int (*dispose_image)(void *);
static void *(*create_parameters)(unsigned);

static void set_integer(void *params, unsigned id, unsigned type, unsigned value)
{
    struct { unsigned type, reserved; uint64_t value, data; } param = { type, 0, value, 0 };
    ((void (*)(void *, unsigned, const void *))(*(void ***)params)[11])(params, id, &param);
}

/* 한글의 그림 넣기 대화상자가 지원하는 확장자. 경로는 엔진의 UTF-16 ABI 그대로 쓴다. */
static int picture_path(const uint16_t *path)
{
    static const char *const extensions[] = { "bmp", "emf", "gif", "jpg", "jpeg", "png", "wmf" };
    if (!path || *path != '/')
        return 0;
    const uint16_t *ext = NULL;
    for (; *path; path++) {
        if (*path == '/')
            ext = NULL;
        else if (*path == '.')
            ext = path + 1;
    }
    if (!ext || path - ext < 3 || path - ext > 4)
        return 0;
    char suffix[5] = {0};
    size_t len = 0;
    for (; ext < path; ext++) {
        unsigned c = *ext | 0x20;
        if (c < 'a' || c > 'z')
            return 0;
        suffix[len++] = (char)c;
    }
    for (size_t i = 0; i < sizeof extensions / sizeof *extensions; i++)
        if (strcmp(suffix, extensions[i]) == 0)
            return 1;
    return 0;
}

static int insert_picture(void *ctrl, const uint16_t *path)
{
    typedef void *(*getter)(void *);
    void *widget = ((getter)(hwp_base + CTRL_ACTIVE_WIDGET))(ctrl);
    void *site = widget ? ((getter)(hwp_base + WIDGET_VIEW_SITE))(widget) : NULL;
    void *doc = site ? ((getter)(hwp_base + VIEW_SITE_DOCUMENT))(site) : NULL;
    if (!doc)
        return 0;

    void *image = NULL;
    unsigned width = 0, height = 0;
    if (load_image(path, &image) || !image)
        return 0;
    int err = image_width(image, &width) || image_height(image, &height);
    dispose_image(image);
    if (err || !width || !height)
        return 0;

    /* HWP 단위(7200/인치)로 환산하고, 큰 그림은 비율을 유지한 채 줄인다. */
    const double max_width = 34000, max_height = 48000;
    double scale = 7200.0 / 96.0;
    if (width * scale > max_width)
        scale = max_width / width;
    if (height * scale > max_height)
        scale = max_height / height;
    int size[2] = { (int)(width * scale + 0.5), (int)(height * scale + 0.5) };
    for (size_t i = 0; i < 2; i++)
        if (!size[i])
            size[i] = 1;

    /* hwp 자신의 그림 개체 삽입 함수가 파일을 문서에 내장하고 실행 취소 이력을 남긴다. */
    void *params = create_parameters(SHAPE_OBJECT_PARAMS);
    if (!params)
        return 0;
    /* 기본 배치는 CHwpCtrlCtrl::InsertPicture에서 가져온다. */
    set_integer(params, 0x4000, PARAM_UINT, 1);  /* 글자처럼 취급 */
    set_integer(params, 0x4015, PARAM_UINT, 1);
    set_integer(params, 0x400a, PARAM_UINT, 4);
    set_integer(params, 0x400c, PARAM_UINT, 2);
    set_integer(params, 0x400b, PARAM_INT, size[0]);
    set_integer(params, 0x400d, PARAM_INT, size[1]);
    void *shape = NULL;
    typedef int (*insert_fn)(void *, void *, void **, const uint16_t *, const int *, void **);
    int result = ((insert_fn)(hwp_base + INSERT_PICTURE))(NULL, doc, &params, path, size, &shape);
    ((void (*)(void *))(*(void ***)params)[2])(params);   /* IHncParameterSet::Release */
    return result;
}

typedef int (*open_fn)(void *, const uint16_t *, int, int);

__attribute__((visibility("hidden"))) int
hoffice_drop_open(void *ctrl, const uint16_t *path, open_fn original_open)
{
    if (!picture_path(path))
        return original_open(ctrl, path, 0, 0);

    int inserted = insert_picture(ctrl, path);
    if (debug)
        fprintf(stderr, "hoffice-picture-drop: %s\n", inserted ? "삽입 완료" : "삽입 실패");
    return 1;  /* 삽입 실패 시에도 그림을 새 문서로 열지 않는다. */
}

/* 원래 호출 직전: rbp=컨트롤러, [rsp]=UTF-16 경로, r14=가상 함수 Open. */
extern void hoffice_drop_bridge(void) __attribute__((visibility("hidden")));
__asm__(".pushsection .text\n"
        ".type hoffice_drop_bridge,@function\n"
        "hoffice_drop_bridge:\n"
        "mov %rbp,%rdi\n"
        "mov 8(%rsp),%rsi\n"
        "mov %r14,%rdx\n"
        "jmp hoffice_drop_open\n"
        ".size hoffice_drop_bridge,.-hoffice_drop_bridge\n"
        ".popsection\n");

__attribute__((visibility("hidden"))) int
hoffice_hwp_patch_call(uintptr_t offset, const char expected[14], void (*bridge)(void));

__attribute__((visibility("hidden"))) void hoffice_picture_drop_init(uintptr_t base)
{
    load_image = dlsym(RTLD_DEFAULT, "GdipLoadImageFromFile");
    image_width = dlsym(RTLD_DEFAULT, "GdipGetImageWidth");
    image_height = dlsym(RTLD_DEFAULT, "GdipGetImageHeight");
    dispose_image = dlsym(RTLD_DEFAULT, "GdipDisposeImage");
    create_parameters = dlsym(RTLD_DEFAULT, "HwpCreateParameterSet");
    if (!load_image || !image_width || !image_height || !dispose_image || !create_parameters)
        return;
    hwp_base = base;
    debug = getenv("HOFFICE_DEBUG") != NULL;
    int patched = hoffice_hwp_patch_call(DROP_OPEN_CALL,
        "\x31\xc9\x31\xd2\x48\x8b\x34\x24\x48\x89\xef\x41\xff\xd6", hoffice_drop_bridge);
    if (debug)
        fprintf(stderr, "hoffice-picture-drop: %s\n", patched ? "설치 완료" : "설치 실패");
}
