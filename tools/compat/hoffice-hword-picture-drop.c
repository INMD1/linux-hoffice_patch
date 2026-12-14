/* Files from the desktop launcher and picture drops in Linux x86-64 Hword. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <iconv.h>
#include <limits.h>
#include <link.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    IS_PICTURE = 0x1fa220,
    FRAME_MANAGER = 0x201fd0,
    ACTIVE_FRAME = 0x202280,
    INSERT_PICTURE = 0x2004b0,
    PARAMETER_CALL = 0x200574,
    ALLOC_STRING_LEN = 0x167bb0, /* SysAllocStringLen@plt */
    CLEAR_PARAMETER = 0x167870,  /* tagHNCPARAM::ParamClear@plt */
    EXECUTE_ACTION = 0x1fa5a0,
    DISPATCH_FILE = 0x200780,
    DROP_CALL = 0x4004b9,
};

static const unsigned char build_id[] = {
    0x43, 0x77, 0xa4, 0xa5, 0xd6, 0xc2, 0xcb, 0xc1, 0x24, 0x6b,
    0x91, 0x5f, 0x9e, 0x0c, 0xc3, 0x24, 0xfb, 0x5c, 0xd3, 0x6f,
};
static uintptr_t base;
static bool debug;

static void log_drop(const char *message)
{
    if (debug)
        fprintf(stderr, "hoffice-hword-picture-drop: %s\n", message);
}

/* Qt 5 x86-64: QString points to QArrayData; QList<QString> stores
 * pointer-sized QString objects inline in its slots. */
struct string_data {
    int refcount;
    int size;
    unsigned allocation;
    ptrdiff_t offset;
};
struct qt_string {
    const struct string_data *data;
};
struct list_data {
    int refcount;
    int allocation;
    int begin;
    int end;
    struct qt_string slots[];
};
struct qt_string_list {
    const struct list_data *data;
};

_Static_assert(offsetof(struct string_data, offset) == 16, "Qt 5 string layout");
_Static_assert(offsetof(struct list_data, slots) == 16, "Qt 5 list layout");

static const uint16_t *string_units(const struct qt_string *path)
{
    return (const void *)((const char *)path->data + path->data->offset);
}

/* Follow File > Open's per-file dispatch (0x24bf70), including the user's
 * window preference. The drop dispatcher would insert image arguments into
 * the preceding document. */
static void open_document(void *manager, const struct qt_string *path)
{
    enum { OFFICE = 0x1c6e10, SETTINGS = 0x1c6b70, GET_INT = 0x321d00,
           OPEN_DOCUMENT = 0x1ff930 };
    typedef void *(*get_fn)(void *);
    typedef void (*setting_fn)(void *, int, int *);
    typedef bool (*open_fn)(void *, const struct qt_string *, int, int, int);
    void *frame = manager ? ((get_fn)(base + ACTIVE_FRAME))(manager) : NULL;
    if (!frame)
        return;
    void *office = ((void *(*)(void))(base + OFFICE))();
    void *settings = ((get_fn)(base + SETTINGS))(office);
    int preference = 0;
    ((setting_fn)(base + GET_INT))(settings, 0x22, &preference);
    ((open_fn)(base + OPEN_DOCUMENT))(frame, path, preference, 4, 0);
}

/* The startup routine creates a blank frame but never reads its Qt parser's
 * positional arguments. It installs the application's own event filter once
 * the frame is ready. Open the requested documents then. Capture the launch
 * directory before Hword starts indexing fonts. */
enum {
    STARTUP_FILTER_RETURN = 0x1c6168,
    INSTALL_FILTER_SLOT = 0x7e6038,
    DESTROY_STRING = 0x1c6770,
    DESTROY_STRING_LIST = 0x1c67a0,
};
typedef void (*install_filter_fn)(void *, void *);
static install_filter_fn install_filter;
static void (*positional_arguments)(struct qt_string_list *, const void *);
static void (*from_utf8)(struct qt_string *, const char *, int);
static struct qt_string *(*append_string)(struct qt_string *, const struct qt_string *);
static char launch_directory[PATH_MAX + 1];

static void dispatch_startup_files(void *application, void *filter)
{
    install_filter(application, filter);
    if ((uintptr_t)__builtin_return_address(0) != base + STARTUP_FILTER_RETURN ||
        application != filter)
        return;

    /* Restore Qt's import before any document can open a nested event loop. */
    *(install_filter_fn *)(base + INSTALL_FILTER_SLOT) = install_filter;
    struct qt_string_list paths;
    positional_arguments(&paths, (const char *)application + 0x28);
    void *manager = ((void *(*)(void))(base + FRAME_MANAGER))();
    for (int i = paths.data->begin; i < paths.data->end; i++) {
        const struct qt_string *path = &paths.data->slots[i];
        if (!path->data->size)
            continue;
        struct qt_string absolute = {0};
        if (string_units(path)[0] != '/') {
            if (!launch_directory[0])
                continue;
            from_utf8(&absolute, launch_directory, (int)strlen(launch_directory));
            append_string(&absolute, path);
            path = &absolute;
        }
        open_document(manager, path);
        if (absolute.data)
            ((void (*)(struct qt_string *))(base + DESTROY_STRING))(&absolute);
    }
    ((void (*)(struct qt_string_list *))(base + DESTROY_STRING_LIST))(&paths);
}

static void enable_startup_files(void)
{
    /* Verify the parser offset and the post-start call site. In this build
     * the Qt import is outside GNU_RELRO. Support lazy and eager binding. */
    static const unsigned char parser_arg[] = {0x48, 0x8d, 0x73, 0x28};
    static const unsigned char filter_call[] = {
        0x48, 0x89, 0xde, 0x48, 0x89, 0xdf, 0xe8, 0xa8, 0x10, 0xfa, 0xff
    };
    if (memcmp((void *)(base + 0x1c6145), parser_arg, sizeof parser_arg) ||
        memcmp((void *)(base + STARTUP_FILTER_RETURN - sizeof filter_call),
               filter_call, sizeof filter_call))
        return;
    install_filter_fn *slot = (install_filter_fn *)(base + INSTALL_FILTER_SLOT);
    install_filter = dlsym(RTLD_DEFAULT, "_ZN7QObject18installEventFilterEPS_");
    positional_arguments = dlsym(RTLD_DEFAULT, "_ZNK18QCommandLineParser19positionalArgumentsEv");
    from_utf8 = dlsym(RTLD_DEFAULT, "_ZN7QString15fromUtf8_helperEPKci");
    append_string = dlsym(RTLD_DEFAULT, "_ZN7QString6appendERKS_");
    if (!install_filter || !positional_arguments || !from_utf8 || !append_string ||
        (*slot != (install_filter_fn)(base + 0x167216) && *slot != install_filter))
        return;
    if (getcwd(launch_directory, PATH_MAX)) {
        size_t n = strlen(launch_directory);
        if (launch_directory[n - 1] != '/')
            memcpy(launch_directory + n, "/", 2);
    } else {
        launch_directory[0] = '\0';
    }
    *slot = dispatch_startup_files;
}

static bool picture_path(void *frame, const struct qt_string *path)
{
    static const char *const extensions[] = {
        "bmp", "gif", "jfif", "jpe", "jpeg", "jpg", "png",
    };
    (void)frame;
    if (!path || !path->data || path->data->size <= 0)
        return false;
    const struct string_data *data = path->data;
    const uint16_t *units = string_units(path);
    int start = data->size;
    while (start > 0 && units[start - 1] != '.' && units[start - 1] != '/')
        start--;
    int length = data->size - start;
    if (start == 0 || units[start - 1] != '.' || length < 3 || length > 4)
        return false;

    char suffix[5] = {0};
    for (int i = 0; i < length; i++) {
        unsigned unit = units[start + i] | 0x20;
        if (unit < 'a' || unit > 'z')
            return false;
        suffix[i] = (char)unit;
    }
    for (size_t i = 0; i < sizeof extensions / sizeof *extensions; i++)
        if (strcmp(suffix, extensions[i]) == 0)
            return true;
    return false;
}

static bool regular_file(const struct qt_string *path)
{
    if (!path || !path->data || path->data->size <= 0 || path->data->size >= PATH_MAX)
        return false;

    char filename[PATH_MAX];
    char *input = (char *)string_units(path);
    char *output = filename;
    size_t input_left = path->data->size * sizeof(uint16_t);
    size_t output_left = sizeof filename - 1;
    iconv_t converter = iconv_open("UTF-8", "UTF-16LE");
    if (converter == (iconv_t)-1)
        return false;
    size_t result = iconv(converter, &input, &input_left, &output, &output_left);
    iconv_close(converter);
    if (result == (size_t)-1 || memchr(filename, '\0', output - filename))
        return false;
    *output = '\0';

    struct stat st;
    return stat(filename, &st) == 0 && S_ISREG(st.st_mode);
}

/* Hword's tagHNCPARAM, as passed to SetItemValue at 0x2005b1. On success
 * SetItemValue transfers ownership and sets a flag in the source parameter.
 * ParamClear observes that flag and frees an untransferred BSTR on failure. */
struct parameter {
    uint16_t type, flags;
    uint32_t reserved;
    union { uint16_t *string; float real; unsigned integer; } value;
    void *extra;
};
_Static_assert(sizeof(struct parameter) == 24, "HNC parameter layout");

static int execute_picture(void *frame, const struct qt_string *path, void **set,
                           int width, int height)
{
    typedef uint16_t *(*alloc_fn)(const uint16_t *, unsigned);
    typedef int (*set_fn)(void *, unsigned, struct parameter *);
    typedef void (*clear_fn)(struct parameter *);
    typedef bool (*action_fn)(void *, unsigned, void **);

    /* SysAllocStringLen copies exactly the QString's UTF-16 code units. */
    uint16_t *name = ((alloc_fn)(base + ALLOC_STRING_LEN))(string_units(path), path->data->size);
    if (!name)
        return 0;
    struct {
        unsigned id;
        struct parameter value;
    } items[] = {
        { 0x200, { .type = 1,  .value.string = name } },
        { 0x201, { .type = 10, .value.real = (float)width } },
        { 0x202, { .type = 10, .value.real = (float)height } },
        { 0x204, { .type = 9,  .value.integer = 0 } },
        { 0x205, { .type = 9,  .value.integer = 1 } },
    };
    set_fn set_item = (set_fn)(*(void ***)*set)[0x58 / sizeof(void *)];
    for (size_t i = 0; i < sizeof items / sizeof *items; i++) {
        int stored = set_item(*set, items[i].id, &items[i].value);
        ((clear_fn)(base + CLEAR_PARAMETER))(&items[i].value);
        if (!stored)
            return 0;
    }
    /* This native helper checks CreateAction, returns Execute's status and
     * releases the action. The caller releases the set and destroys QImage. */
    return ((action_fn)(base + EXECUTE_ACTION))(frame, 0xd402, set);
}

/* QDropEvent layout from the bundled Qt constructor and setDropAction. */
struct drop_event {
    unsigned char prefix[0x12], flags, padding[0x30 - 0x13];
    unsigned possible_actions, drop_action;
};
_Static_assert(offsetof(struct drop_event, drop_action) == 0x34, "Qt 5 event layout");

static void drop_files(struct drop_event *event, const struct qt_string_list *paths)
{
    typedef void *(*manager_fn)(void);
    typedef void *(*active_fn)(void *);
    typedef bool (*file_fn)(void *, const struct qt_string *);
    enum { CopyAction = 1, Accepted = 4 };

    event->flags &= ~Accepted;
    event->drop_action = 0;
    if (!(event->possible_actions & CopyAction) || !paths || !paths->data)
        return;
    const struct list_data *list = paths->data;
    if (list->begin < 0 || list->begin >= list->end || list->end > list->allocation)
        return;

    void *manager = ((manager_fn)(base + FRAME_MANAGER))();
    void *frame = manager ? ((active_fn)(base + ACTIVE_FRAME))(manager) : NULL;
    if (!frame) {
        log_drop("no active frame");
        return;
    }

    /* dropEvent already limits the list to 32 URLs (0x400561).
     * toLocalFile() returns an empty QString for non-local URLs. */
    bool handled = false;
    for (int i = list->begin; i < list->end; i++) {
        const struct qt_string *path = &list->slots[i];
        if (picture_path(frame, path) && regular_file(path)) {
            bool inserted = ((file_fn)(base + INSERT_PICTURE))(frame, path);
            handled |= inserted;
            log_drop(inserted ? "picture inserted" : "picture insertion failed");
        }
    }
    for (int i = list->begin; i < list->end; i++) {
        const struct qt_string *path = &list->slots[i];
        if (!path->data || path->data->size <= 0 || picture_path(NULL, path) || !regular_file(path))
            continue;
        frame = ((active_fn)(base + ACTIVE_FRAME))(manager);
        if (frame)
            handled |= ((file_fn)(base + DISPATCH_FILE))(frame, path);
    }
    if (handled) {
        event->drop_action = CopyAction;
        event->flags |= Accepted;
    }
}

static bool segment_bounds(const struct dl_phdr_info *info, const ElfW(Phdr) *ph,
                           uintptr_t *start, uintptr_t *end)
{
    return ph->p_memsz != 0 && ph->p_filesz <= ph->p_memsz &&
           !__builtin_add_overflow(info->dlpi_addr, ph->p_vaddr, start) &&
           !__builtin_add_overflow(*start, ph->p_memsz, end);
}

static bool matches_build_id(const struct dl_phdr_info *info, const ElfW(Phdr) *ph)
{
    uintptr_t start, end;
    if (!segment_bounds(info, ph, &start, &end))
        return false;
    bool readable = false;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *load = &info->dlpi_phdr[i];
        uintptr_t low, high;
        if (load->p_type == PT_LOAD && (load->p_flags & PF_R) &&
            segment_bounds(info, load, &low, &high) && low <= start && end <= high) {
            readable = true;
            break;
        }
    }
    if (!readable)
        return false;
    const unsigned char *note = (const void *)start;
    size_t remaining = ph->p_filesz;
    while (remaining >= sizeof(ElfW(Nhdr))) {
        ElfW(Nhdr) header;
        memcpy(&header, note, sizeof header);
        note += sizeof header;
        remaining -= sizeof header;
        size_t name_size = ((size_t)header.n_namesz + 3) & ~(size_t)3;
        size_t desc_size = ((size_t)header.n_descsz + 3) & ~(size_t)3;
        if (name_size > remaining || desc_size > remaining - name_size)
            break;
        if (header.n_type == NT_GNU_BUILD_ID && header.n_namesz == 4 &&
            header.n_descsz == sizeof build_id && memcmp(note, "GNU", 4) == 0 &&
            memcmp(note + name_size, build_id, sizeof build_id) == 0)
            return true;
        note += name_size + desc_size;
        remaining -= name_size + desc_size;
    }
    return false;
}

static int find_hword(struct dl_phdr_info *info, size_t size, void *result)
{
    (void)size;
    if (info->dlpi_name && info->dlpi_name[0])
        return 0;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_NOTE && matches_build_id(info, ph)) {
            *(uintptr_t *)result = info->dlpi_addr;
            return 1;
        }
    }
    return 1;
}

static void encode_jump(unsigned char *code, uintptr_t target)
{
    /* jmp *0(%rip), followed by the absolute destination. */
    memcpy(code, "\xff\x25\x00\x00\x00\x00", 6);
    memcpy(code + 6, &target, sizeof target);
}

static void *map_thunk_page(uintptr_t hint, size_t page_size)
{
    void *page = mmap((void *)hint, page_size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page != MAP_FAILED && (uintptr_t)page != hint) {
        munmap(page, page_size);
        return MAP_FAILED;
    }
    return page;
}

enum { JUMP_SIZE = 14 };

static unsigned char *make_drop_thunk(size_t page_size)
{
    /* All hints fit rel32. Keep the space above the PIE free for brk. */
    void *thunk = MAP_FAILED;
    for (uintptr_t offset = 0x1000000; offset <= 0x10000000 && offset < base;
         offset += 0x1000000) {
        thunk = map_thunk_page(base - offset, page_size);
        if (thunk != MAP_FAILED)
            break;
    }
    for (uintptr_t offset = 0x40000000; thunk == MAP_FAILED && offset <= 0x70000000 &&
         offset <= UINTPTR_MAX - base; offset += 0x1000000)
        thunk = map_thunk_page(base + offset, page_size);
    if (thunk == MAP_FAILED)
        return NULL;

    encode_jump(thunk, (uintptr_t)drop_files);
    encode_jump((unsigned char *)thunk + JUMP_SIZE, (uintptr_t)execute_picture);
    __builtin___clear_cache((char *)thunk, (char *)thunk + 2 * JUMP_SIZE);
    if (mprotect(thunk, page_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(thunk, page_size);
        return NULL;
    }
    return thunk;
}

static void set_call_target(unsigned char *call, uintptr_t offset, const void *target)
{
    /* Both entries in the thunk page are within rel32 range of both sites. */
    int32_t displacement = (intptr_t)target - (intptr_t)(base + offset + 5);
    memcpy(call + 1, &displacement, sizeof displacement);
}

struct code_patch {
    uintptr_t offset;
    size_t size;
    const char *original;
    const void *replacement;
};

static void write_patches(const struct code_patch *patches, size_t count, bool install)
{
    for (size_t i = 0; i < count; i++) {
        const struct code_patch *p = &patches[i];
        char *site = (char *)(base + p->offset);
        memcpy(site, install ? p->replacement : p->original, p->size);
        __builtin___clear_cache(site, site + p->size);
    }
}

static bool apply_patches(const struct code_patch *patches, size_t count, size_t page_size)
{
    const int rx = PROT_READ | PROT_EXEC;
    const int rwx = rx | PROT_WRITE;
    void *pages[count];
    size_t acquired = 0;

    /* Sites are in address order and each fits within a single 4 KiB page. */
    for (size_t i = 0; i < count; i++) {
        uintptr_t address = base + patches[i].offset;
        void *page = (void *)(address & ~(uintptr_t)(page_size - 1));
        if (acquired && pages[acquired - 1] == page)
            continue;
        if (mprotect(page, page_size, rwx) != 0) {
            log_drop("could not make code page writable");
            goto restore;
        }
        pages[acquired++] = page;
    }

    write_patches(patches, count, true);
    for (size_t i = 0; i < acquired; i++) {
        if (mprotect(pages[i], page_size, rx) == 0)
            continue;
        log_drop("could not restore code permissions; rolling back hooks");
        for (size_t j = 0; j < i; j++)
            if (mprotect(pages[j], page_size, rwx) != 0)
                goto fatal;
        write_patches(patches, count, false);
        goto restore;
    }
    return true;

restore:
    for (size_t i = 0; i < acquired; i++)
        if (mprotect(pages[i], page_size, rx) != 0 &&
            mprotect(pages[i], page_size, rx) != 0)
            goto fatal;
    return false;

fatal:
    log_drop("code page rollback failed");
    _exit(126);
}

static void __attribute__((constructor)) install_hword_file_handlers(void)
{
    /* This Build ID belongs to a PIE with a nonzero load bias. */
    dl_iterate_phdr(find_hword, &base);
    if (!base)
        return;

    enable_startup_files();
    const char *disabled = getenv("HOFFICE_NO_HWORD_PICTURE_DROP");
    if (disabled && strcmp(disabled, "1") == 0)
        return;

    const char *debug_env = getenv("HOFFICE_DEBUG");
    debug = debug_env && strcmp(debug_env, "1") == 0;

    unsigned char classifier[18];
    unsigned char call[5] = {0xe8};
    unsigned char parameter_call[5] = {0xe8};
#define SITE(offset, original, replacement) {offset, sizeof(original) - 1, original, replacement}
    const struct code_patch patches[] = {
        SITE(IS_PICTURE, "\x41\x54\x55\x53\x48\x83\xec\x20\x48"
                         "\x8d\x5c\x24\x08\x4c\x8d\x64\x24\x18", classifier),
        /* 0x20053b initialized the old parameter slot to NULL. Test the new
         * set in r12. On NULL, r12d is already the false return value and
         * 0x2004f9 destroys the QImage. Otherwise store the set at 0x20055c. */
        SITE(0x200551, "\x48\x85\xff\x74\x06\x48\x8b\x07",
             "\x4d\x85\xe4\x75\x06\xeb\xa1\x90"),
        /* With QImage and the set live, marshal (rbp, r13, &set, r15d, r14d)
         * to the five SysV argument registers. Keep the call at 0x200574 in
         * its original exception cleanup range. */
        SITE(0x200561, "\x4c\x8d\xa4\x24\x90\x00\x00\x00\xba\xff\xff\xff\xff\x4c\x89\xee\x4c\x89\xe7",
             "\x48\x89\xef\x4c\x89\xee\x48\x8d\x54\x24\x08\x44\x89\xf9\x45\x89\xf0\x66\x90"),
        SITE(PARAMETER_CALL, "\xe8\x57\x05\x00\x00", parameter_call),
        /* mov %eax,%r12d; jmp 0x2006ff (release set, then destroy QImage). */
        SITE(0x200579, "\x48\x8b\xbc\x24\x90\x00\x00\x00", "\x41\x89\xc4\xe9\x7e\x01\x00\x00"),
        /* After releasing the set, keep the checked result in r12d. */
        SITE(0x20070f, "\x41\xbc\x01\x00\x00\x00", "\x66\x0f\x1f\x44\x00\x00"),
        /* For a nonempty URL list, pass the event (rbp) in rdi. The next
         * instruction loads the QStringList pointer into rsi. */
        SITE(0x4004b1, "\x49\x8b\x7c\x24\x30", "\x48\x89\xef\x66\x90"),
        SITE(DROP_CALL, "\xe8\x72\x10\x0c\x00", call),
        /* Skip acceptProposedAction and continue at the list destructor. */
        SITE(0x4004be, "\x8b\x45\x38\x80\x4d\x12\x04\x89\x45\x34",
             "\xeb\x08\x0f\x1f\x84\x00\x00\x00\x00\x00"),
    };
#undef SITE
    const size_t count = sizeof patches / sizeof *patches;
    for (size_t i = 0; i < count; i++) {
        if (memcmp((void *)(base + patches[i].offset), patches[i].original, patches[i].size)) {
            log_drop("original code mismatch");
            return;
        }
    }

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size < 4096) {
        log_drop("unsupported page size");
        return;
    }
    unsigned char *thunk = make_drop_thunk(page_size);
    if (!thunk) {
        log_drop("could not allocate drop thunk");
        return;
    }

    memset(classifier, 0x90, sizeof classifier);
    encode_jump(classifier, (uintptr_t)picture_path);
    set_call_target(call, DROP_CALL, thunk);
    set_call_target(parameter_call, PARAMETER_CALL, thunk + JUMP_SIZE);
    if (!apply_patches(patches, count, page_size)) {
        munmap(thunk, page_size);
        return;
    }
    log_drop("hooks installed");
}
