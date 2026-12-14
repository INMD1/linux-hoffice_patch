/* Restore the quick-open button already wired by Linux Hword's workspace panel. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <link.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <uchar.h>
#include <unistd.h>

static void *(*button_widget)(void *);
static void (*pixmap_ctor)(void *, const char *const *);
static void (*pixmap_dtor)(void *);
static void (*icon_ctor)(void *, const void *);
static void (*icon_dtor)(void *);
static void (*set_icon)(void *, const void *);

static void show_quick_open(void *button)
{
    /* The virtual visibility setter accepts 0=visible and 2=collapsed. */
    void **vtable = *(void ***)button;
    ((void (*)(void *, int))vtable[0xa8 / sizeof(void *)])(button, 0);

    void *widget = button_widget(button);
    if (!widget)
        return;

    static const char *const plus[] = {
        "13 13 3 1", ". c None", "o c #f0f0f0", "+ c #42474d",
        ".............", ".............", ".....ooo.....", ".....o+o.....",
        ".....o+o.....", "..oooo+oooo..", "..o+++++++o..", "..oooo+oooo..",
        ".....o+o.....", ".....o+o.....", ".....ooo.....", ".............",
        ".............",
    };
    /* Qt 5.11 x86-64 storage for QPixmap and QIcon. */
    _Alignas(max_align_t) unsigned char pixmap[64];
    void *icon;
    pixmap_ctor(pixmap, plus);
    icon_ctor(&icon, pixmap);
    set_icon(widget, &icon);
    icon_dtor(&icon);
    pixmap_dtor(pixmap);
}

static int contains(const struct dl_phdr_info *info, unsigned type, unsigned flags,
                    uintptr_t offset, size_t size)
{
    for (size_t i = 0; i < info->dlpi_phnum; ++i) {
        const ElfW(Phdr) *phdr = &info->dlpi_phdr[i];
        if (phdr->p_type == type && (phdr->p_flags & flags) == flags &&
            offset >= phdr->p_vaddr &&
            size <= phdr->p_filesz &&
            offset - phdr->p_vaddr <= phdr->p_filesz - size)
            return 1;
    }
    return 0;
}

static int patch_hword(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    (void)data;
    if (info->dlpi_name[0])
        return 0;

    static const unsigned char build_note[] = {
        4, 0, 0, 0, 20, 0, 0, 0, NT_GNU_BUILD_ID, 0, 0, 0, 'G', 'N', 'U', 0,
        0x43, 0x77, 0xa4, 0xa5, 0xd6, 0xc2, 0xcb, 0xc1, 0x24, 0x6b,
        0x91, 0x5f, 0x9e, 0x0c, 0xc3, 0x24, 0xfb, 0x5c, 0xd3, 0x6f,
    };
    static const char16_t menu_id[] = u"IDC_HwdTaskWnd";
    static const unsigned char original[] = {
        0xbe, 2, 0, 0, 0, 0x48, 0x8b, 0x07, 0xff, 0x90, 0xa8, 0, 0, 0,
    };
    const uintptr_t base = info->dlpi_addr;
    const uintptr_t widget_offset = 0x49e9c0;
    unsigned char *site = (unsigned char *)(base + 0x4e4aff);
    if (!contains(info, PT_NOTE, PF_R, 0x274, sizeof(build_note)) ||
        memcmp((const void *)(base + 0x274), build_note, sizeof(build_note)) ||
        !contains(info, PT_LOAD, PF_R, 0x626a98, sizeof(menu_id)) ||
        memcmp((const void *)(base + 0x626a98), menu_id, sizeof(menu_id)) ||
        !contains(info, PT_LOAD, PF_R | PF_X, widget_offset, 1) ||
        !contains(info, PT_LOAD, PF_R | PF_X, 0x4e4aff, sizeof(original)) ||
        memcmp(site, original, sizeof(original)))
        return 1;

    pixmap_ctor = dlsym(RTLD_DEFAULT, "_ZN7QPixmapC1EPKPKc");
    pixmap_dtor = dlsym(RTLD_DEFAULT, "_ZN7QPixmapD1Ev");
    icon_ctor = dlsym(RTLD_DEFAULT, "_ZN5QIconC1ERK7QPixmap");
    icon_dtor = dlsym(RTLD_DEFAULT, "_ZN5QIconD1Ev");
    set_icon = dlsym(RTLD_DEFAULT, "_ZN15QAbstractButton7setIconERK5QIcon");
    if (!pixmap_ctor || !pixmap_dtor || !icon_ctor || !icon_dtor || !set_icon)
        return 1;
    button_widget = (void *(*)(void *))(base + widget_offset);

    /* movabs show_quick_open,%rax; call *%rax; nop. The button is in %rdi. */
    unsigned char replacement[] = {
        0x48, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xd0, 0x90, 0x90,
    };
    uintptr_t hook = (uintptr_t)show_quick_open;
    memcpy(replacement + 2, &hook, sizeof(hook));

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        return 1;
    uintptr_t address = (uintptr_t)site;
    uintptr_t first = address - address % page_size;
    uintptr_t last = address + sizeof(original) - 1;
    size_t span = last - last % page_size - first + page_size;
    void *page = (void *)first;
    if (mprotect(page, span, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
        memcpy(site, replacement, sizeof(replacement));
        if (mprotect(page, span, PROT_READ | PROT_EXEC) != 0) {
            memcpy(site, original, sizeof(original));
            if (mprotect(page, span, PROT_READ | PROT_EXEC) != 0)
                _exit(126);
        }
    }
    return 1;
}

__attribute__((constructor)) static void init_hword_workspace(void)
{
    const char *disabled = getenv("HOFFICE_NO_HWORD_WORKSPACE");
    if (!disabled || strcmp(disabled, "1") != 0)
        dl_iterate_phdr(patch_hword, NULL);
}
