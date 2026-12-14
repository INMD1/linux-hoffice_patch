/* 한글 2024의 작업 창 빠른 열기: Linux 한글이 이미 만드는 메뉴 버튼을 표시한다. */
#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void *(*workspace_widget)(void *);
static void (*q_pixmap_ctor)(void *, const char *const *);
static void (*q_pixmap_dtor)(void *);
static void (*q_icon_ctor)(void *, const void *);
static void (*q_icon_dtor)(void *);
static void (*q_set_icon)(void *, const void *);

static void show_workspace_menu(void *button)
{
    /* 기존 가상 함수의 visibility 인자: 0=표시, 2=접기. 연결된 메뉴는 그대로 사용한다. */
    ((void (*)(void *, int))(*(void ***)button)[0xa8 / sizeof(void *)])(button, 0);
    void *widget = workspace_widget(button);
    if (!widget)
        return;
    static const char *const plus[] = {
        "13 13 3 1", ". c None", "o c #f0f0f0", "+ c #42474d",
        ".............", ".............", ".....ooo.....", ".....o+o.....",
        ".....o+o.....", "..oooo+oooo..", "..o+++++++o..", "..oooo+oooo..",
        ".....o+o.....", ".....o+o.....", ".....ooo.....", ".............", ".............",
    };
    /* Qt 5.11 x86-64 QPixmap (QPaintDevice 기반): 정렬된 저장 공간만 제공한다. */
    _Alignas(max_align_t) unsigned char pixmap[64];
    void *icon;   /* Qt 5.11 QIcon: 공유 데이터 포인터 한 개 */
    q_pixmap_ctor(pixmap, plus);
    q_icon_ctor(&icon, pixmap);
    q_set_icon(widget, &icon);
    q_icon_dtor(&icon);
    q_pixmap_dtor(pixmap);
}

__attribute__((visibility("hidden"))) int
hoffice_hwp_patch_call(uintptr_t offset, const char expected[14], void (*bridge)(void));

__attribute__((visibility("hidden"))) void hoffice_hwp_workspace_init(uintptr_t base)
{
    q_pixmap_ctor = dlsym(RTLD_DEFAULT, "_ZN7QPixmapC1EPKPKc");
    q_pixmap_dtor = dlsym(RTLD_DEFAULT, "_ZN7QPixmapD1Ev");
    q_icon_ctor = dlsym(RTLD_DEFAULT, "_ZN5QIconC1ERK7QPixmap");
    q_icon_dtor = dlsym(RTLD_DEFAULT, "_ZN5QIconD1Ev");
    q_set_icon = dlsym(RTLD_DEFAULT, "_ZN15QAbstractButton7setIconERK5QIcon");
    if (!q_pixmap_ctor || !q_pixmap_dtor || !q_icon_ctor || !q_icon_dtor || !q_set_icon)
        return;

    workspace_widget = (void *(*)(void *))(base + 0x499600);
    int ok = hoffice_hwp_patch_call(0x4e1aff,
        "\xbe\x02\x00\x00\x00\x48\x8b\x07\xff\x90\xa8\x00\x00\x00",
        (void (*)(void))show_workspace_menu);
    if (getenv("HOFFICE_DEBUG"))
        fprintf(stderr, "hoffice-workspace: 설치 %s\n", ok ? "완료" : "실패");
}
