/*
 * linux-hoffice 런타임 호환 shim (run-*.sh 래퍼에서 LD_PRELOAD).
 *
 * 1) 한셀 libhclunix-qt.so는 글꼴 이름 콤보박스 갱신 루틴에서
 *    GetHclFontListInfo()와 CHclFontListInfo::Initialize()를 직접 호출하지만,
 *    배포된 어떤 바이너리도 이 두 심볼을 내보내지 않는다. 지연 바인딩이라
 *    기동은 되지만 해당 경로가 실행되는 순간 "symbol lookup error"로 종료된다.
 *    호출부는 GetHclFontListInfo()가 NULL이면 Initialize 이하를 건너뛰므로
 *    NULL을 반환해 안전하게 우회한다.
 *
 * 2) 번들 libqgsttools_p_vaapi_fix.so(Qt Multimedia GStreamer 도구)는
 *    snd_device_name_* (ALSA)를 쓰면서 libasound를 링크하지 않는다.
 *    이 shim이 libasound.so.2를 DT_NEEDED로 가져와 전역 심볼 범위에 올린다.
 *    (빌드 시 -Wl,--no-as-needed -lasound 필수)
 *
 * 3) 클립보드 조회 캐시 (입력 지연 완화).
 *    UI 갱신 타이머가 키 입력/클릭마다 "붙여넣기 가능?"을 확인하려고 libhsp의
 *    Win32 에뮬레이션 IsClipboardFormatAvailable / GetPriorityClipboardFormat /
 *    CountClipboardFormats를 반복 호출한다. 각 호출은 X 서버 왕복(선택 소유자 조회,
 *    XWayland에서는 Wayland 클립보드 브리지까지)과 이미지 포맷 목록 생성을 동반해
 *    GUI 스레드를 막는다(조회 대기 중 중첩 이벤트 루프에서 같은 타이머가 재진입해
 *    호출이 더 불어난다). 결과를 캐시하고 다음 경우에 무효화한다.
 *      - Qt QClipboard::dataChanged (외부 앱의 복사 포함, XFixes 기반)
 *      - 앱 자신의 OpenClipboard/CloseClipboard/EmptyClipboard/SetClipboardData
 *      - 안전망 TTL (신호 연결 성공 시 CACHE_TTL_SIGNAL_NS, 실패 시 CACHE_TTL_NS)
 *    Qt에 링크하지 않는다: 이 shim은 LD_PRELOAD로 자식 프로세스에도 상속되므로,
 *    Qt 심볼은 한컴 프로세스 안에서 처음 클립보드를 조회할 때 dlsym으로만 찾는다.
 *    HOFFICE_NO_CLIPBOARD_CACHE=1 이면 캐시를 끈다.
 *
 * 4) 네트워크(FUSE) 문서 읽기 캐시: hoffice-filecache.c
 * 5) 한글 창 나누기(분할 보기) 구현: hoffice-splitview.c
 * 6) 한글·한워드: 다른 앱에서 복사한 그림을 커서 위치에 붙여넣기: hoffice-clipboard-image.c
 *    (HOFFICE_NO_CLIPBOARD_IMAGE=1 이면 끈다)
 * 7) 한워드: 시스템 입력기 조합 수명 주기·후보창 위치 보정: hoffice-hword-ime.c
 *    (HOFFICE_NO_HWORD_IME=1 이면 끈다)
 * 8) 한워드: 그림 파일 끌어놓기를 커서 위치 삽입으로 처리: hoffice-hword-picture-drop.c
 *    (HOFFICE_NO_HWORD_PICTURE_DROP=1 이면 끈다)
 * 9) 한워드: 작업 창 '+' 빠른 열기 단추 표시: hoffice-hword-workspace.c
 *    (HOFFICE_NO_HWORD_WORKSPACE=1 이면 끈다)
 * 7)~9)는 각 파일의 생성자가 한워드 빌드 ID와 원래 바이트를 확인한 뒤에만 적용한다.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* HCellFontListInfo* GetHclFontListInfo() */
void *_Z18GetHclFontListInfov(void)
{
    return 0;
}

/* void CHclFontListInfo::Initialize(IHclMarker*) */
void _ZN16CHclFontListInfo10InitializeEP10IHclMarker(void *self, void *marker)
{
    (void)self;
    (void)marker;
}

/* ---- 3) 클립보드 조회 캐시 ------------------------------------------------ */

#define CACHE_TTL_NS (300 * 1000000LL)
#define CACHE_TTL_SIGNAL_NS (10 * 1000000000LL)
#define CACHE_SLOTS 32

typedef int BOOL;
typedef unsigned int UINT;

struct cb_entry {
    int used;
    int64_t when;
    uint64_t key;   /* 형식 번호 또는 우선순위 목록 해시 */
    int kind;       /* 0: IsAvailable, 1: GetPriority, 2: Count */
    int value;
};

static pthread_mutex_t cb_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cb_entry cb_cache[CACHE_SLOTS];
static int cb_next;
static int cb_disabled = -1;
static int cb_hooked;   /* dataChanged 연결 성공 여부 */

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static int cache_enabled(void)
{
    if (cb_disabled < 0) {
        const char *e = getenv("HOFFICE_NO_CLIPBOARD_CACHE");
        cb_disabled = e && *e && strcmp(e, "0") != 0;
    }
    return !cb_disabled;
}

static int cache_get(int kind, uint64_t key, int *value)
{
    int found = 0;
    int64_t now = now_ns();
    pthread_mutex_lock(&cb_lock);
    for (int i = 0; i < CACHE_SLOTS; i++) {
        struct cb_entry *e = &cb_cache[i];
        if (e->used && e->kind == kind && e->key == key &&
            now - e->when < (cb_hooked ? CACHE_TTL_SIGNAL_NS : CACHE_TTL_NS)) {
            *value = e->value;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&cb_lock);
    return found;
}

static void cache_put(int kind, uint64_t key, int value)
{
    pthread_mutex_lock(&cb_lock);
    struct cb_entry *slot = 0;
    for (int i = 0; i < CACHE_SLOTS && !slot; i++)
        if (cb_cache[i].used && cb_cache[i].kind == kind && cb_cache[i].key == key)
            slot = &cb_cache[i];
    if (!slot) {
        slot = &cb_cache[cb_next];
        cb_next = (cb_next + 1) % CACHE_SLOTS;
    }
    slot->used = 1;
    slot->kind = kind;
    slot->key = key;
    slot->value = value;
    slot->when = now_ns();
    pthread_mutex_unlock(&cb_lock);
}

static void cache_clear(void)
{
    pthread_mutex_lock(&cb_lock);
    memset(cb_cache, 0, sizeof cb_cache);
    pthread_mutex_unlock(&cb_lock);
}

/* libhsp가 없는 프로세스(LD_PRELOAD를 물려받은 자식 등)에서는 0을 반환한다. */
/*
 * QObject::connect(QGuiApplication::clipboard(), &QClipboard::dataChanged, functor)를
 * Qt 헤더/링크 없이 재현한다. Qt 5 Itanium ABI 기준:
 *   - QtPrivate::QSlotObjectBase = { QAtomicInt m_ref; ImplFn m_impl; }
 *     ImplFn(int which, QSlotObjectBase *self, QObject *receiver, void **args, bool *ret),
 *     which: 0=Destroy, 1=Call
 *   - 비가상 멤버 함수 포인터 = { 함수 주소, this 보정 0 }
 *   - QMetaObject::Connection(포인터 하나, 비자명 소멸자)은 숨은 sret 인자로 반환
 */
struct qslotobj {
    int ref;
    void (*impl)(int which, struct qslotobj *self, void *receiver, void **args, char *ret);
};

static void clipboard_changed_slot(int which, struct qslotobj *self, void *receiver, void **args, char *ret)
{
    (void)receiver;
    (void)args;
    (void)ret;
    if (which == 0)
        free(self);
    else if (which == 1) {
        cache_clear();
        if (getenv("HOFFICE_DEBUG"))
            fprintf(stderr, "hoffice-compat: 클립보드 변경 -> 캐시 무효화\n");
    }
}

static void clipboard_hook(void)
{
    static int tried;
    /* QClipboard는 GUI(메인) 스레드에서 QGuiApplication이 생긴 뒤에만 만든다. */
    if (tried || gettid() != getpid())
        return;
    void *(*clipboard)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "_ZN15QGuiApplication9clipboardEv");
    void *signal = dlsym(RTLD_DEFAULT, "_ZN10QClipboard11dataChangedEv");
    void *meta = dlsym(RTLD_DEFAULT, "_ZN10QClipboard16staticMetaObjectE");
    void (*connect_impl)(void *ret, const void *sender, void **signal, const void *receiver,
                         void **slot, void *slot_obj, int type, const int *types, const void *meta) =
        (void (*)(void *, const void *, void **, const void *, void **, void *, int, const int *, const void *))
            dlsym(RTLD_DEFAULT, "_ZN7QObject11connectImplEPKS_PPvS1_S3_PN9QtPrivate15QSlotObjectBaseEN2Qt14ConnectionTypeEPKiPK11QMetaObject");
    if (!clipboard || !signal || !meta || !connect_impl)
        return;
    void **app = (void **)dlsym(RTLD_DEFAULT, "_ZN16QCoreApplication4selfE");
    if (!app || !*app)
        return;   /* 아직 앱 객체가 없음: 다음 호출에서 다시 시도 */
    tried = 1;
    void *cb = clipboard();
    if (!cb)
        return;
    struct qslotobj *slot = calloc(1, sizeof *slot);
    if (!slot)
        return;
    slot->ref = 1;
    slot->impl = clipboard_changed_slot;
    void *member_fn[2] = { signal, 0 };
    void *connection = 0;   /* 연결을 유지하려고 해제하지 않는다 */
    connect_impl(&connection, cb, member_fn, cb, 0, slot, 0 /* AutoConnection */, 0, meta);
    cb_hooked = connection != 0;
    if (getenv("HOFFICE_DEBUG"))
        fprintf(stderr, "hoffice-compat: QClipboard::dataChanged 연결 %s\n", cb_hooked ? "성공" : "실패");
}

#define REAL(name) \
    static __typeof__(name) *real_##name; \
    if (!real_##name) real_##name = (__typeof__(name) *)dlsym(RTLD_NEXT, #name); \
    if (!real_##name) return 0; \
    if (cache_enabled()) clipboard_hook()

BOOL IsClipboardFormatAvailable(UINT format)
{
    REAL(IsClipboardFormatAvailable);
    int v;
    if (cache_enabled() && cache_get(0, format, &v))
        return v;
    v = real_IsClipboardFormatAvailable(format);
    if (cache_enabled())
        cache_put(0, format, v);
    return v;
}

int GetPriorityClipboardFormat(UINT *list, int count)
{
    REAL(GetPriorityClipboardFormat);
    if (!cache_enabled() || !list || count <= 0)
        return real_GetPriorityClipboardFormat(list, count);
    uint64_t h = 1469598103934665603ULL;   /* FNV-1a */
    for (int i = 0; i < count; i++) {
        h ^= list[i];
        h *= 1099511628211ULL;
    }
    h ^= (uint64_t)count << 56;
    int v;
    if (cache_get(1, h, &v))
        return v;
    v = real_GetPriorityClipboardFormat(list, count);
    cache_put(1, h, v);
    return v;
}

int CountClipboardFormats(void)
{
    REAL(CountClipboardFormats);
    int v;
    if (cache_enabled() && cache_get(2, 0, &v))
        return v;
    v = real_CountClipboardFormats();
    if (cache_enabled())
        cache_put(2, 0, v);
    return v;
}

/* 앱 자신이 클립보드를 열거나 바꾸면 캐시를 비운다. */
BOOL OpenClipboard(void *hwnd)
{
    REAL(OpenClipboard);
    cache_clear();
    return real_OpenClipboard(hwnd);
}

BOOL CloseClipboard(void)
{
    REAL(CloseClipboard);
    BOOL r = real_CloseClipboard();
    cache_clear();
    return r;
}

BOOL EmptyClipboard(void)
{
    REAL(EmptyClipboard);
    cache_clear();
    return real_EmptyClipboard();
}

void *SetClipboardData(UINT format, void *data)
{
    REAL(SetClipboardData);
    void *r = real_SetClipboardData(format, data);
    cache_clear();
    return r;
}
