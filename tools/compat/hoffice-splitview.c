/*
 * 한글(hwp) 창 나누기(분할 보기) 구현 — hoffice-compat shim의 일부(LD_PRELOAD).
 *
 * 리눅스판 hwp에는 창 나누기의 "틀"은 모두 있다.
 *   - 문서 탭 영역(hanul::DocumentTabItemImpl)은 행 분할기 1개 + 열 분할기 2개로
 *     네 칸(pane)을 만들고, pane 맵(std::map<ViewPos, QWidget*>)으로 각 칸의 보기를 관리한다.
 *       ViewPos 0 = 왼쪽 위, 2 = 오른쪽 위, 1 = 왼쪽 아래(기본 보기), 3 = 오른쪽 아래
 *   - 스크롤바 위/왼쪽의 분할 손잡이를 끌면 칸 크기가 바뀌고 SplitStateChanged(bool)가 나간다.
 *   - 보기 위젯(눈금자 + 엔진 보기를 담는 HwndHost)은 같은 문서에 몇 개든 만들 수 있고,
 *     엔진(IHwpDocument)도 보기 여러 개를 지원한다(윈도우판 창 나누기와 같은 경로).
 *   - 스크롤바 → 칸 슬롯도 네 칸을 전제로 짜여 있고, 탭 아이템의 "현재 보기"(+0xc8)를
 *     바꾸는 함수도 있다.
 * 빠진 것은 (1) SplitStateChanged를 받아 빈 칸에 보기를 만들고 없애는 코드,
 * (2) 클릭(포커스)한 칸을 현재 보기로 바꾸는 코드, (3) 보기의 스크롤 정보를 그 칸의
 * 스크롤바로 보내는 규칙(원래는 "현재 보기면 아래/왼쪽 막대"뿐), (4) 탭을 닫을 때 추가
 * 보기를 정리하는 코드다. 이 파일이 그 넷을 채운다.
 *
 * 방식: hwp(빌드 ID 78ada8aa…)의 함수 5개 입구를 이 파일의 함수로 가는 절대 점프로 덮는다.
 * 원래 함수는 짧아서 같은 일을 여기서 그대로 다시 한다(트램펄린 불필요).
 *   0x4bb2f0  DocumentTabItemImpl::SplitStateChanged(bool) 신호 발생 → 발생 + 칸 동기화
 *   0x2d6e40  보기 스크롤 정보 → 스크롤바 반영       → 칸 위치 기준으로 막대 선택
 *   0x2d7bf0  문서 탭 아이템 닫기(문서/보기 정리)       → 추가 보기를 먼저 정리
 *   0x2d7b60/0x2d7ba0  문서 탭 아이템 소멸자(창 닫기)  → 모든 칸의 엔진 보기를 먼저 정리
 * 프레임 액터의 메뉴 실행과 상태 조회도 연결하고, QApplication::focusChanged에서
 * 포커스를 받은 칸을 현재 보기로 만든다.
 *
 * build-deb.sh는 shim 없이 실행돼도 안전하도록 분할 상태 설정 함수(0x3e9d00/0x3e9eb0)가
 * 항상 "나누지 않음"으로 동작하게 정적 패치한다. 이 파일은 훅 설치에 성공하면 그 세
 * 명령어를 원래대로 되돌려 분할을 다시 허용한다(설치에 실패하면 그대로 두어 분할 비활성).
 *
 * 바이트가 하나라도 예상과 다르면 아무것도 바꾸지 않는다. HOFFICE_NO_SPLITVIEW=1이면 끈다.
 * HOFFICE_DEBUG=1이면 동작을 stderr에 기록한다.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static const unsigned char HWP_BUILD_ID[20] = {
    0x78, 0xad, 0xa8, 0xaa, 0xdb, 0x67, 0xff, 0x61, 0x89, 0xc1,
    0x24, 0xc9, 0xea, 0x44, 0xd5, 0xd9, 0xfb, 0xbe, 0xcf, 0x73,
};

static uintptr_t B;   /* hwp 적재 주소 */
static uintptr_t text_first, text_end;
static int dbg;
#define AT(off) ((void *)(B + (off)))
#define FLD(obj, off) (*(void **)((char *)(obj) + (off)))
#define LOG(...) do { if (dbg) fprintf(stderr, "hoffice-splitview: " __VA_ARGS__); } while (0)

/* ---- hwp 내부 함수/자료 (오프셋은 빌드 ID 78ada8aa… 기준) ------------------- */
enum {
    OFF_IMPL_IS_ROW = 0x3e9a10,   /* bool Impl::isRowSplit()      (행 분할기 sizes 둘 다 > 0) */
    OFF_IMPL_IS_COL = 0x3e9a60,   /* bool Impl::isColumnSplit() */
    OFF_IMPL_GET_PANE = 0x3e98b0, /* QWidget *Impl::pane(ViewPos) (없으면 NULL) */
    OFF_IMPL_SET_PANE = 0x3e9b90, /* void Impl::setPane(ViewPos, QWidget*) (칸 레이아웃에 넣고 맵에 기록) */
    OFF_IMPL_ROW_RATIO = 0x3e97c0,
    OFF_IMPL_COL_RATIO = 0x3e97e0,
    OFF_IMPL_SET_ROW = 0x3e9d00,
    OFF_IMPL_SET_COL = 0x3e9eb0,
    OFF_QPOINTER_GET = 0x499600,  /* QPointer<Impl> d 읽기: 탭 아이템 → Impl */
    OFF_VIEW_CTOR = 0x2d63d0,     /* ViewWidget::ViewWidget(ctrl, doc, bool init) */
    OFF_VIEW_DESTROY = 0x2d5e70,  /* ViewWidget: 엔진 보기/눈금자 정리 */
    OFF_VIEW_VTABLE = 0x80c990,
    OFF_CTRL_SET_ACTIVE = 0x2e0df0, /* ctrl: 현재 탭의 현재 보기 = w (프레임 명령 대상도 바뀜) */
    OFF_CTRL_TABS = 0x2e0e20,     /* ctrl → 문서 탭 위젯 */
    OFF_TABS_CURRENT = 0x2d6a10,  /* 문서 탭 위젯 → 현재 탭 아이템 */
    OFF_TABS_HBAR = 0x3e50f0,     /* QScrollBar *(tabs, 0 왼쪽 | 1 오른쪽) */
    OFF_TABS_VBAR = 0x3e5110,     /* QScrollBar *(tabs, 0 위 | 1 아래) */
    OFF_TABS_PICK_BAR = 0x2d6de0, /* 원래의 막대 선택 규칙 */
    OFF_CTRL_FRAME = 0x2e06d0,
    OFF_CTRL_UI_FRAME = 0x2e06c0,
    OFF_CTRL_CAN_EXECUTE = 0x2e0e70,
    OFF_FRAME_IS_MODAL = 0x2c7590,
    OFF_FRAME_COMMAND_STATE = 0x2c7690,
    OFF_FRAME_DETACH_DOC = 0x2cb580,
    OFF_IMPL_META = 0x832f80,     /* DocumentTabItemImpl::staticMetaObject */

    OFF_TAB_VTABLE = 0x80ce18,
    OFF_TAB_BASE_DTOR = 0x3e8990, /* DocumentTabItem 기반 소멸자(Impl 삭제 포함) */

    HOOK_SIGNAL = 0x4bb2f0,
    HOOK_SCROLL = 0x2d6e40,
    HOOK_TAB_CLOSE = 0x2d7bf0,
    HOOK_TAB_DTOR = 0x2d7b60,
    HOOK_TAB_DTOR_DELETE = 0x2d7ba0,
    SPLIT_MENU_CALL = 0x1f2c85,
    SPLIT_MENU_STATUS = 0x2d4096,

    VIEW_SIZE = 0x98,
    VIEW_CTRL = 0x50, VIEW_DOC = 0x58, VIEW_HSCROLL = 0x60, VIEW_VSCROLL = 0x7c,
    TAB_CTRL = 0xb0, TAB_DOC = 0xc0, TAB_ACTIVE = 0xc8,
    IMPL_MAP_HEADER = 0x40, IMPL_MAP_COUNT = 0x60,
};

typedef char (*fn_bool_p)(void *);
typedef void *(*fn_p_p)(void *);
typedef void *(*fn_p_pi)(void *, int);
typedef void (*fn_v_p)(void *);
typedef void (*fn_v_pp)(void *, void *);
typedef void (*fn_v_pip)(void *, int, void *);

#define CALL(type, off, ...) ((type)AT(off))(__VA_ARGS__)

/* ---- Qt / libstdc++ (링크하지 않고 dlsym) ------------------------------------- */
static void (*q_activate)(void *, const void *, int, void **);
static char (*q_block_signals)(void *, char);
static void (*q_set_range)(void *, int, int);
static void (*q_set_page_step)(void *, int);
static void (*q_set_value)(void *, int);
static void (*q_hide)(void *);
static void (*q_delete_later)(void *);
static void *(*cxx_new)(size_t);
static void (*cxx_delete)(void *);
static void *(*rb_erase)(void *, void *);
static void (*q_connect)(void *, const void *, void **, const void *, void **, void *, int,
                         const int *, const void *);
static void (*q_connection_dtor)(void *);

static int resolve(void)
{
#define SYM(var, name) if (!(*(void **)&var = dlsym(RTLD_DEFAULT, name))) { LOG("심볼 없음: %s\n", name); return 0; }
    SYM(q_activate, "_ZN11QMetaObject8activateEP7QObjectPKS_iPPv");
    SYM(q_block_signals, "_ZN7QObject12blockSignalsEb");
    SYM(q_set_range, "_ZN15QAbstractSlider8setRangeEii");
    SYM(q_set_page_step, "_ZN15QAbstractSlider11setPageStepEi");
    SYM(q_set_value, "_ZN15QAbstractSlider8setValueEi");
    SYM(q_hide, "_ZN7QWidget4hideEv");
    SYM(q_delete_later, "_ZN7QObject11deleteLaterEv");
    SYM(cxx_new, "_Znwm");
    SYM(cxx_delete, "_ZdlPv");
    SYM(rb_erase, "_ZSt28_Rb_tree_rebalance_for_erasePSt18_Rb_tree_node_baseRS_");
    SYM(q_connect, "_ZN7QObject11connectImplEPKS_PPvS1_S3_PN9QtPrivate15QSlotObjectBaseEN2Qt14ConnectionTypeEPKiPK11QMetaObject");
    SYM(q_connection_dtor, "_ZN11QMetaObject10ConnectionD1Ev");
#undef SYM
    return 1;
}

/* ---- pane 맵 ---------------------------------------------------------------- */
static void *pane(void *impl, int pos)
{
    return CALL(fn_p_pi, OFF_IMPL_GET_PANE, impl, pos);
}

static int pane_pos(void *impl, void *w)
{
    for (int pos = 0; pos < 4; pos++)
        if (w && pane(impl, pos) == w)
            return pos;
    return -1;
}

/* std::map<int, QWidget*> 노드: 색(4)+부모/왼쪽/오른쪽(8씩) 뒤 +0x20 키, +0x28 값 */
static void pane_erase(void *impl, int pos)
{
    char *header = (char *)impl + IMPL_MAP_HEADER;
    char *n = FLD(header, 8);   /* 루트 */
    while (n) {
        int key = *(int *)(n + 0x20);
        if (key == pos) {
            cxx_delete(rb_erase(n, header));
            (*(size_t *)((char *)impl + IMPL_MAP_COUNT))--;
            return;
        }
        n = key > pos ? FLD(n, 0x10) : FLD(n, 0x18);
    }
}

static int is_view(void *w)
{
    return w && *(void **)w == AT(OFF_VIEW_VTABLE);
}

/* 보기 위젯이 속한 (현재) 탭 아이템과 Impl. 현재 탭의 칸이 아니면 0. */
static void *tab_of(void *ctrl, void **impl_out)
{
    void *tabs = CALL(fn_p_p, OFF_CTRL_TABS, ctrl);
    void *tab = tabs ? CALL(fn_p_p, OFF_TABS_CURRENT, tabs) : 0;
    void *impl = tab ? CALL(fn_p_p, OFF_QPOINTER_GET, tab) : 0;
    if (impl_out)
        *impl_out = impl;
    return impl ? tab : 0;
}

/* ---- 스크롤바 --------------------------------------------------------------- */
/*
 * 막대 → 칸 슬롯(0x2d6ad0 등)의 규칙과 같은 기준으로 "이 막대를 움직이는 칸"을 정한다.
 *   위 세로 막대: 열 분할이고 오른쪽 위가 현재 보기면 2, 아니면 0
 *   아래 세로 막대: 열 분할이고 오른쪽 아래가 현재 보기면 3, 아니면 1
 *   왼쪽 가로 막대: 행 분할이고 왼쪽 위가 현재 보기면 0, 아니면 1
 *   오른쪽 가로 막대: 행 분할이고 오른쪽 위가 현재 보기면 2, 아니면 3
 * 그 칸의 스크롤 정보만 막대에 반영해야 두 칸이 한 막대를 두고 싸우지 않는다.
 */
static int bar_owner(void *impl, void *active, int vertical, int idx)
{
    char row = CALL(fn_bool_p, OFF_IMPL_IS_ROW, impl);
    char col = CALL(fn_bool_p, OFF_IMPL_IS_COL, impl);
    if (vertical)
        return idx == 0 ? (col && pane(impl, 2) == active ? 2 : 0)
                        : (col && pane(impl, 3) == active ? 3 : 1);
    return idx == 0 ? (row && pane(impl, 0) == active ? 0 : 1)
                    : (row && pane(impl, 2) == active ? 2 : 3);
}

struct scrollinfo { unsigned cb, mask; int min, max; unsigned page; int pos, track; };

static void apply_bar(void *sb, const struct scrollinfo *si)
{
    if (!sb || !si)
        return;
    char blocked = q_block_signals(sb, 1);
    q_set_range(sb, si->min, si->max - (int)si->page);
    q_set_page_step(sb, (int)si->page);
    q_set_value(sb, si->pos);
    q_block_signals(sb, blocked);
}

static void connect_shortcuts(void *view);
static void connect_focus(void);

/* 0x2d6e40 대체: void (DocumentTabWidget *tabs, ViewWidget *w, int bar(0 가로/1 세로), SCROLLINFO *si) */
static void hk_scroll(void *tabs, void *w, int bar, const struct scrollinfo *si)
{
    void *tab = CALL(fn_p_p, OFF_TABS_CURRENT, tabs);
    void *impl = tab ? CALL(fn_p_p, OFF_QPOINTER_GET, tab) : 0;
    int pos = impl ? pane_pos(impl, w) : -1;
    if (pos == 1 && is_view(w)) {
        connect_focus();
        connect_shortcuts(w);
    }
    if (pos < 0) {   /* 칸이 아닌 보기: 원래 규칙 */
        apply_bar(((void *(*)(void *, void *, int))AT(OFF_TABS_PICK_BAR))(tabs, w, bar), si);
        return;
    }
    int vertical = bar == 1;
    int idx = vertical ? (pos == 0 || pos == 2 ? 0 : 1) : (pos == 0 || pos == 1 ? 0 : 1);
    if (bar_owner(impl, FLD(tab, TAB_ACTIVE), vertical, idx) != pos)
        return;
    apply_bar(CALL(fn_p_pi, vertical ? OFF_TABS_VBAR : OFF_TABS_HBAR, tabs, idx), si);
}

/* 칸마다 저장된 스크롤 정보(ViewWidget +0x60 가로, +0x7c 세로)로 막대를 다시 맞춘다. */
static void resync_bars(void *impl, void *ctrl)
{
    void *tabs = CALL(fn_p_p, OFF_CTRL_TABS, ctrl);
    if (!tabs)
        return;
    for (int pos = 0; pos < 4; pos++) {
        void *w = pane(impl, pos);
        if (!w)
            continue;
        for (int bar = 0; bar < 2; bar++) {
            const struct scrollinfo *si = (void *)((char *)w + (bar ? VIEW_VSCROLL : VIEW_HSCROLL));
            if (si->cb)
                hk_scroll(tabs, w, bar, si);
        }
    }
}

/* ---- 현재 보기 전환 ----------------------------------------------------------- */
static void set_active(void *impl, void *ctrl, void *w)
{
    CALL(fn_v_pp, OFF_CTRL_SET_ACTIVE, ctrl, w);
    resync_bars(impl, ctrl);
}

static void *qobject_parent(void *o)
{
    void *d = FLD(o, 8);           /* QObject::d_ptr (QObjectData*) */
    return d ? FLD(d, 0x10) : 0;   /* QObjectData::parent */
}

static void *focus_view(void *now)
{
    void *w = now;
    for (int depth = 0; w && depth < 12 && !is_view(w); depth++)
        w = qobject_parent(w);
    return is_view(w) ? w : NULL;
}

static void on_focus_changed(void *now)
{
    void *w = focus_view(now);
    if (!w)
        return;
    void *ctrl = FLD(w, VIEW_CTRL), *impl;
    void *tab = ctrl ? tab_of(ctrl, &impl) : 0;
    if (!tab || !FLD(tab, TAB_DOC) || pane_pos(impl, w) < 0)
        return;
    connect_shortcuts(w);
    if (FLD(tab, TAB_ACTIVE) == w)
        return;
    LOG("현재 보기 -> 칸 %d\n", pane_pos(impl, w));
    set_active(impl, ctrl, w);
}

struct qslotobj {
    int ref;
    void (*impl)(int which, struct qslotobj *self, void *receiver, void **args, char *ret);
};

static int connect_slot(void *sender, void *signal, void *receiver, struct qslotobj *slot, const void *meta)
{
    slot->ref = 1;
    void *member_fn[2] = { signal, 0 };
    void *connection = 0;
    q_connect(&connection, sender, member_fn, receiver, 0, slot, 0, 0, meta);
    int ok = connection != 0;
    q_connection_dtor(&connection);   /* 핸들의 참조만 해제한다. 연결은 QObject가 관리한다. */
    return ok;
}

static void focus_slot(int which, struct qslotobj *self, void *receiver, void **args, char *ret)
{
    (void)receiver;
    (void)ret;
    if (which == 0)
        free(self);
    else if (which == 1)
        on_focus_changed(*(void **)args[2]);   /* focusChanged(QWidget *old, QWidget *now) */
}

static void connect_focus(void)
{
    static int done;
    if (done)
        return;
    void **app = dlsym(RTLD_DEFAULT, "_ZN16QCoreApplication4selfE");
    void *signal = dlsym(RTLD_DEFAULT, "_ZN12QApplication12focusChangedEP7QWidgetS1_");
    void *meta = dlsym(RTLD_DEFAULT, "_ZN12QApplication16staticMetaObjectE");
    if (!app || !*app || !signal || !meta)
        return;
    struct qslotobj *slot = calloc(1, sizeof *slot);
    if (!slot)
        return;
    done = 1;
    slot->impl = focus_slot;
    int ok = connect_slot(*app, signal, *app, slot, meta);
    LOG("QApplication::focusChanged 연결 %s\n", ok ? "성공" : "실패");
}

/* Windows Hwp.UxXml.dll의 가로/세로 단축키를 Linux의 기존 분할 함수에 연결한다. */
struct shortcut_slot {
    struct qslotobj base;
    struct shortcut_slot *next;
    void *window;
    int key, row;
};

static struct shortcut_slot *shortcuts;   /* GUI 스레드 전용, Qt가 부모와 함께 제거 */
static void *(*q_focus_widget)(void);

enum { SPLIT_VERT = 0xd392, SPLIT_HORIZ, SPLIT_ALL, SPLIT_NONE };
static int split_ready;

static int is_split_action(unsigned action)
{
    return action >= SPLIT_VERT && action <= SPLIT_NONE;
}

static void *split_menu_impl(void *ctrl, void *frame)
{
    if (!split_ready || !frame || *(char *)((char *)ctrl + 0x60) ||
        CALL(fn_bool_p, OFF_FRAME_IS_MODAL, frame))
        return NULL;
    void *impl;
    void *tab = tab_of(ctrl, &impl);
    return tab && FLD(tab, TAB_DOC) && is_view(pane(impl, 1)) ? impl : NULL;
}

static void set_split_axis(void *impl, int row, char enable)
{
    if (CALL(fn_bool_p, row ? OFF_IMPL_IS_ROW : OFF_IMPL_IS_COL, impl) == enable)
        return;
    if (enable)
        CALL(void (*)(void *, double), row ? OFF_IMPL_ROW_RATIO : OFF_IMPL_COL_RATIO, impl, 0.5);
    CALL(void (*)(void *, char), row ? OFF_IMPL_SET_ROW : OFF_IMPL_SET_COL, impl, enable);
}

/* SplitScreen*의 UI 명령 ID는 남아 있지만, Linux 프레임에는 실행 구현이 없다.
 * 메뉴는 선택한 배치로 맞추고, 기존 단축키는 각 축을 토글한다. */
__attribute__((visibility("hidden"))) int
hoffice_hwp_split_menu(void *ctrl, unsigned action)
{
    if (!is_split_action(action))
        return CALL(int (*)(void *, unsigned), OFF_CTRL_CAN_EXECUTE, ctrl, action);
    void *impl = split_menu_impl(ctrl, CALL(fn_p_p, OFF_CTRL_UI_FRAME, ctrl));
    if (!impl)
        return 0;

    set_split_axis(impl, 1, action == SPLIT_HORIZ || action == SPLIT_ALL);
    set_split_axis(impl, 0, action == SPLIT_VERT || action == SPLIT_ALL);
    LOG("메뉴: 행 %d 열 %d\n", CALL(fn_bool_p, OFF_IMPL_IS_ROW, impl), CALL(fn_bool_p, OFF_IMPL_IS_COL, impl));
    return 0;  /* 분할은 여기서 완료. 엔진에는 이 프레임 명령을 다시 보내지 않는다. */
}

/* 클릭한 프레임 액터의 CanExecute 호출 지점: r13=컨트롤러, rbp=UI 명령 정의. */
extern void hoffice_hwp_split_menu_bridge(void) __attribute__((visibility("hidden")));
__asm__(".pushsection .text\n"
        ".type hoffice_hwp_split_menu_bridge,@function\n"
        "hoffice_hwp_split_menu_bridge:\n"
        "mov %r13,%rdi\n"
        "mov 0x90(%rbp),%esi\n"
        "jmp hoffice_hwp_split_menu\n"
        ".size hoffice_hwp_split_menu_bridge,.-hoffice_hwp_split_menu_bridge\n"
        ".popsection\n");

/* 원래 리눅스 엔진은 분할 메뉴에서 항상 '나누지 않음'을 선택한다. 실제 보기 상태를 넘긴다. */
__attribute__((visibility("hidden"))) void
hoffice_hwp_split_status(void *ctrl, unsigned action, char *enabled, char *checked)
{
    void *frame = CALL(fn_p_p, OFF_CTRL_UI_FRAME, ctrl);
    if (!is_split_action(action)) {
        CALL(void (*)(void *, unsigned, char *, char *), OFF_FRAME_COMMAND_STATE,
             frame, action, enabled, checked);
        return;
    }
    void *impl = split_menu_impl(ctrl, frame);
    *enabled = impl != NULL;
    *checked = 0;
    if (impl) {
        char row = CALL(fn_bool_p, OFF_IMPL_IS_ROW, impl);
        char col = CALL(fn_bool_p, OFF_IMPL_IS_COL, impl);
        unsigned current = row ? (col ? SPLIT_ALL : SPLIT_HORIZ) : (col ? SPLIT_VERT : SPLIT_NONE);
        *checked = action == current;
    }
}

/* rdi=컨트롤러, rbp=업데이터(명령 ID +0x10), 호출 전 rsp+0xe/+0xf=enabled/checked. */
extern void hoffice_hwp_split_status_bridge(void) __attribute__((visibility("hidden")));
__asm__(".pushsection .text\n"
        ".type hoffice_hwp_split_status_bridge,@function\n"
        "hoffice_hwp_split_status_bridge:\n"
        "mov 0x10(%rbp),%esi\n"
        "lea 0x16(%rsp),%rdx\n"
        "lea 0x17(%rsp),%rcx\n"
        "jmp hoffice_hwp_split_status\n"
        ".size hoffice_hwp_split_status_bridge,.-hoffice_hwp_split_status_bridge\n"
        ".popsection\n");

static void split_shortcut(int which, struct qslotobj *base, void *receiver, void **args, char *ret)
{
    (void)receiver;
    (void)args;
    (void)ret;
    struct shortcut_slot *slot = (void *)base;
    if (which == 0) {
        struct shortcut_slot **p = &shortcuts;
        while (*p && *p != slot)
            p = &(*p)->next;
        if (*p)
            *p = slot->next;
        free(slot);
    } else if (which == 1) {
        void *w = focus_view(q_focus_widget());
        void *ctrl = w ? FLD(w, VIEW_CTRL) : NULL, *impl;
        void *tab = ctrl ? tab_of(ctrl, &impl) : NULL;
        if (!tab || !FLD(tab, TAB_DOC) || pane_pos(impl, w) < 0)
            return;
        int row = slot->row;
        char enable = !CALL(fn_bool_p, row ? OFF_IMPL_IS_ROW : OFF_IMPL_IS_COL, impl);
        set_split_axis(impl, row, enable);
        LOG("단축키: %s %s\n", row ? "가로" : "세로", enable ? "나누기" : "해제");
    }
}

static void connect_shortcuts(void *view)
{
    enum { CTRL = 0x04000000, ALT = 0x08000000 };
    static const struct { int key, second, row; } defs[] = {
        { CTRL | ALT | 'S', 0, 1 },
        { CTRL | 'W', 'H', 1 },
        { CTRL | 'W', 'V', 0 },
    };
    static int resolved;
    static void (*key_ctor)(void *, int, int, int, int);
    static void (*key_dtor)(void *);
    static void (*ctor)(void *, const void *, void *, const char *, const char *, int);
    static void (*no_repeat)(void *, char);
    static void *(*window)(void *);
    static void *signal, *meta;
    if (!resolved) {
        resolved = 1;
        key_ctor = dlsym(RTLD_DEFAULT, "_ZN12QKeySequenceC1Eiiii");
        key_dtor = dlsym(RTLD_DEFAULT, "_ZN12QKeySequenceD1Ev");
        ctor = dlsym(RTLD_DEFAULT, "_ZN9QShortcutC1ERK12QKeySequenceP7QWidgetPKcS6_N2Qt15ShortcutContextE");
        no_repeat = dlsym(RTLD_DEFAULT, "_ZN9QShortcut13setAutoRepeatEb");
        window = dlsym(RTLD_DEFAULT, "_ZNK7QWidget6windowEv");
        q_focus_widget = dlsym(RTLD_DEFAULT, "_ZN12QApplication11focusWidgetEv");
        signal = dlsym(RTLD_DEFAULT, "_ZN9QShortcut9activatedEv");
        meta = dlsym(RTLD_DEFAULT, "_ZN9QShortcut16staticMetaObjectE");
    }
    if (!key_ctor || !key_dtor || !ctor || !no_repeat || !window || !q_focus_widget || !signal || !meta)
        return;
    void *parent = window(view);
    if (!parent || parent == view)   /* 아직 문서 레이아웃에 붙지 않은 보기 */
        return;
    for (size_t i = 0; i < sizeof defs / sizeof *defs; i++) {
        struct shortcut_slot *s = shortcuts;
        while (s && (s->window != parent || s->key != (int)i))
            s = s->next;
        if (s)
            continue;
        s = calloc(1, sizeof *s);
        if (!s)
            return;
        void *key = NULL;    /* Qt 5.11 QKeySequence: 공유 데이터 포인터 하나 */
        void *shortcut = cxx_new(2 * sizeof(void *));  /* Qt 5.11 QShortcut: QObject 기반만 */
        key_ctor(&key, defs[i].key, defs[i].second, 0, 0);
        ctor(shortcut, &key, parent, NULL, NULL, 1 /* WindowShortcut */);
        key_dtor(&key);
        no_repeat(shortcut, 0);
        s->base.impl = split_shortcut;
        s->window = parent;
        s->row = defs[i].row;
        s->key = (int)i;
        s->next = shortcuts;
        shortcuts = s;
        int ok = connect_slot(shortcut, signal, shortcut, &s->base, meta);
        LOG("단축키 %zu 연결 %s\n", i, ok ? "성공" : "실패");
        if (!ok)
            q_delete_later(shortcut);
    }
}

/* ---- 칸 만들기/없애기 --------------------------------------------------------- */
static void destroy_pane(void *impl, int pos, void *w)
{
    pane_erase(impl, pos);
    /* deleteLater 전에도 레이아웃은 갱신된다. 엔진 보기 포인터를 끊기 전에 숨겨
     * 가로↔세로처럼 이어지는 크기 변경이 닫힌 엔진 보기로 전달되지 않게 한다. */
    q_hide(w);
    CALL(fn_v_p, OFF_VIEW_DESTROY, w);   /* 엔진 보기를 먼저 닫는다 */
    q_delete_later(w);
}

static void sync_panes(void *impl)
{
    void *main_view = pane(impl, 1);
    if (!is_view(main_view))
        return;
    void *ctrl = FLD(main_view, VIEW_CTRL), *doc = FLD(main_view, VIEW_DOC), *cur_impl;
    void *tab = tab_of(ctrl, &cur_impl);
    if (!tab || cur_impl != impl)
        return;
    char row = CALL(fn_bool_p, OFF_IMPL_IS_ROW, impl);
    char col = CALL(fn_bool_p, OFF_IMPL_IS_COL, impl);
    const int need[4] = { row, 1, row && col, col };
    void *active = FLD(tab, TAB_ACTIVE);

    /* 먼저 없앨 칸: 현재 보기가 그 칸이면 기본 보기로 옮긴 뒤 정리 */
    for (int pos = 0; pos < 4; pos++) {
        void *w = pane(impl, pos);
        if (need[pos] || !w || pos == 1)
            continue;
        if (w == active) {
            set_active(impl, ctrl, main_view);
            active = main_view;
        }
        LOG("칸 %d 보기 정리\n", pos);
        destroy_pane(impl, pos, w);
    }
    for (int pos = 0; pos < 4; pos++) {
        if (!need[pos] || pane(impl, pos))
            continue;
        void *w = cxx_new(VIEW_SIZE);
        memset(w, 0, VIEW_SIZE);
        ((void (*)(void *, void *, void *, int))AT(OFF_VIEW_CTOR))(w, ctrl, doc, 1);
        CALL(fn_v_pip, OFF_IMPL_SET_PANE, impl, pos, w);
        LOG("칸 %d 보기 생성 %p\n", pos, w);
    }
    resync_bars(impl, ctrl);
}

/* 0x4bb2f0 대체: DocumentTabItemImpl::SplitStateChanged(bool isRowSplitState) 신호 */
static void hk_split_signal(void *impl, char row)
{
    void *args[2] = { 0, &row };
    q_activate(impl, AT(OFF_IMPL_META), 6, args);
    LOG("SplitStateChanged(%s): 행 %d 열 %d\n", row ? "행" : "열",
        CALL(fn_bool_p, OFF_IMPL_IS_ROW, impl), CALL(fn_bool_p, OFF_IMPL_IS_COL, impl));
    sync_panes(impl);
}

/* 0x2d7bf0 대체: 문서 탭 아이템 정리. 추가 칸의 보기를 먼저 닫은 뒤 원래 순서대로
 * 문서를 프레임에서 떼고 삭제, 마지막으로 현재 보기를 정리한다. */
static void hk_tab_close(void *tab)
{
    void *impl = CALL(fn_p_p, OFF_QPOINTER_GET, tab);
    void *active = FLD(tab, TAB_ACTIVE);
    for (int pos = 0; impl && pos < 4; pos++) {
        void *w = pane(impl, pos);
        if (w && w != active && is_view(w)) {
            LOG("탭 닫기: 칸 %d 보기 정리\n", pos);
            destroy_pane(impl, pos, w);
        }
    }
    int active_pos = impl && active ? pane_pos(impl, active) : -1;
    if (active_pos >= 0)   /* 아래에서 해제할 보기가 맵에 남지 않게 */
        pane_erase(impl, active_pos);

    void *frame = CALL(fn_p_p, OFF_CTRL_FRAME, FLD(tab, TAB_CTRL));
    CALL(fn_v_pp, OFF_FRAME_DETACH_DOC, frame, FLD(tab, TAB_DOC));
    void *doc = FLD(tab, TAB_DOC);
    if (doc) {
        (*(void (**)(void *))(*(char **)doc + 0x8))(doc);    /* 가상 삭제 소멸자 */
        FLD(tab, TAB_DOC) = 0;
    }
    active = FLD(tab, TAB_ACTIVE);
    if (active) {
        CALL(fn_v_p, OFF_VIEW_DESTROY, active);
        active = FLD(tab, TAB_ACTIVE);
        if (active)
            (*(void (**)(void *))(*(char **)active + 0x20))(active);   /* delete */
        FLD(tab, TAB_ACTIVE) = 0;
    }
}

/*
 * 0x2d7b60 / 0x2d7ba0 대체: 문서 탭 아이템 소멸자(완전/삭제).
 * 창을 닫으면 hwp는 0x2d7bf0(정리)을 거치지 않고 바로 탭 아이템을 지운다. 그러면 Impl과
 * 함께 보기 위젯이 Qt 자식으로 지워지지만, 엔진 보기에는 콜백 대상(ViewSite) 해제가 전달되지
 * 않아 문서가 아직 살아 있는 동안 유휴 타이머(CHwpView::_OnIdle → _RefreshScrollBar)가 지워진
 * 위젯으로 스크롤 정보를 보낸다(원본에도 있는 해제 후 사용. 한 창일 때는 스크롤 정보가 그대로라
 * 드러나지 않지만, 칸을 나누면 거의 매번 드러난다).
 * 그래서 Impl이 지워지기 전에 모든 칸의 보기에 0x2d7bf0이 쓰는 정리 함수(0x2d5e70: 엔진 보기 창
 * 닫기 + ViewSite 해제 + 눈금자 정리)를 부르고, 나머지는 원래 소멸자와 똑같이 한다.
 */
static void tab_dtor_body(void *tab)
{
    void *impl = CALL(fn_p_p, OFF_QPOINTER_GET, tab);
    for (int pos = 0; impl && pos < 4; pos++) {
        void *w = pane(impl, pos);
        if (is_view(w))
            CALL(fn_v_p, OFF_VIEW_DESTROY, w);   /* 이미 정리됐으면 아무것도 안 함 */
    }
    *(void **)tab = AT(OFF_TAB_VTABLE);
    FLD(tab, 0x10) = (char *)AT(OFF_TAB_VTABLE) + 0x1c0;
    FLD(tab, TAB_CTRL) = 0;
    FLD(tab, TAB_DOC) = 0;
    CALL(fn_v_p, OFF_TAB_BASE_DTOR, tab);
}

static void hk_tab_dtor(void *tab)
{
    tab_dtor_body(tab);
}

static void hk_tab_dtor_delete(void *tab)
{
    tab_dtor_body(tab);
    cxx_delete(tab);
}

/* ---- 설치 ------------------------------------------------------------------- */
struct site { uintptr_t off; const char *orig; const char *patched; };

/* build-deb.sh가 "항상 나누지 않음"으로 바꾼 명령어 → 원래 명령어 */
static const struct site split_enable[] = {
    { 0x3e9d09, "\x89\xf5", "\x31\xed" },             /* mov %esi,%ebp */
    { 0x3e9eb2, "\x41\x89\xf7", "\x45\x31\xff" },     /* mov %esi,%r15d */
    { 0x3e9ec4, "\x40\x84\xf6", "\x45\x84\xff" },     /* test %sil,%sil */
};

struct hook { uintptr_t off; const char *orig; size_t n; void *fn; };

static int find_hwp(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    (void)data;
    if (info->dlpi_name && info->dlpi_name[0])
        return 0;   /* 첫 항목(빈 이름) = 주 실행 파일 */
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
                nh.n_descsz == sizeof HWP_BUILD_ID && memcmp(p + namesz, HWP_BUILD_ID, sizeof HWP_BUILD_ID) == 0) {
                B = info->dlpi_addr;
                for (int j = 0; j < info->dlpi_phnum; j++) {
                    const ElfW(Phdr) *s = &info->dlpi_phdr[j];
                    if (s->p_type == PT_LOAD && s->p_flags == (PF_R | PF_X)) {
                        text_first = s->p_vaddr;
                        text_end = s->p_vaddr + s->p_filesz;
                        break;
                    }
                }
                return 1;
            }
            p += namesz + descsz;
            len -= namesz + descsz;
        }
    }
    return 1;
}

struct text_patch { uintptr_t addr; size_t n; unsigned char bytes[26]; };

static int in_text(uintptr_t off, size_t n)
{
    return off >= text_first && off < text_end && n <= text_end - off;
}

/* 모든 페이지의 쓰기 권한을 먼저 확보한다. 일부만 바뀐 훅으로 실행하지 않는다. */
static int patch_text(const struct text_patch *patches, size_t count)
{
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0)
        return 0;
    uintptr_t pages[2 * count];
    size_t n_pages = 0;
    int ok = 0;
    for (size_t i = 0; i < count; i++) {
        uintptr_t start = patches[i].addr & ~(uintptr_t)(page_size - 1);
        uintptr_t end = patches[i].addr + patches[i].n - 1;
        for (uintptr_t a = start; a <= end; a += page_size) {
            size_t j = 0;
            while (j < n_pages && pages[j] != a)
                j++;
            if (j == n_pages) {
                if (mprotect((void *)a, page_size, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
                    goto restore;
                pages[n_pages++] = a;
            }
        }
    }
    for (size_t i = 0; i < count; i++) {
        char *addr = (char *)patches[i].addr;
        memcpy(addr, patches[i].bytes, patches[i].n);
        __builtin___clear_cache(addr, addr + patches[i].n);
    }
    ok = 1;
restore:
    for (size_t i = 0; i < n_pages; i++)
        if (mprotect((void *)pages[i], page_size, PROT_READ | PROT_EXEC) != 0)
            LOG("코드 페이지 권한 복원 실패\n");
    return ok;
}

static int make_call_patch(struct text_patch *patch, uintptr_t offset, const char *expected,
                           size_t n, void (*bridge)(void))
{
    if (n < 12 || n > sizeof patch->bytes || !in_text(offset, n) || memcmp(AT(offset), expected, n) != 0)
        return 0;
    patch->addr = B + offset;
    patch->n = n;
    memset(patch->bytes, 0x90, n);
    patch->bytes[0] = 0x48;   /* movabs $bridge,%rax; call *%rax */
    patch->bytes[1] = 0xb8;
    uint64_t addr = (uintptr_t)bridge;
    memcpy(patch->bytes + 2, &addr, sizeof addr);
    patch->bytes[10] = 0xff;
    patch->bytes[11] = 0xd0;
    return 1;
}

/* 그림 드롭과 작업 창은 같은 hwp 빌드 검증을 공유한다. */
__attribute__((visibility("hidden"))) int
hoffice_hwp_patch_call(uintptr_t offset, const char expected[14], void (*bridge)(void))
{
    struct text_patch patch;
    return make_call_patch(&patch, offset, expected, 14, bridge) && patch_text(&patch, 1);
}

__attribute__((visibility("hidden"))) void hoffice_picture_drop_init(uintptr_t base);
__attribute__((visibility("hidden"))) void hoffice_hwp_workspace_init(uintptr_t base);
__attribute__((visibility("hidden"))) void hoffice_clipboard_image_init(void);

__attribute__((constructor)) static void hwp_init(void)
{
    dl_iterate_phdr(find_hwp, 0);
    if (!B)
        return;   /* hwp가 아니거나 다른 빌드 */
    dbg = getenv("HOFFICE_DEBUG") != 0;
    hoffice_picture_drop_init(B);
    hoffice_hwp_workspace_init(B);
    hoffice_clipboard_image_init();

    static const char state_orig[] = "\xe8\x25\xc6\x00\x00\x8b\x75\x10\x48\x8d\x4c\x24\x0f"
                                     "\x48\x8d\x54\x24\x0e\x48\x89\xc7\xe8\xe0\x35\xff\xff";
    struct text_patch state_patch;
    if (!make_call_patch(&state_patch, SPLIT_MENU_STATUS, state_orig, sizeof state_orig - 1,
                         hoffice_hwp_split_status_bridge)) {
        LOG("분할 메뉴 상태 바이트 불일치: 설치 안 함\n");
        return;
    }
    const char *off = getenv("HOFFICE_NO_SPLITVIEW");
    if (off && *off && strcmp(off, "0") != 0) {
        patch_text(&state_patch, 1);   /* 분할 메뉴도 비활성으로 표시한다. */
        return;
    }

    const struct hook hooks[] = {
        { HOOK_SIGNAL, "\x48\x83\xec\x28\xba\x06\x00\x00\x00\x40\x88\x74\x24\x0c\x48\x8d", 16, (void *)hk_split_signal },
        { HOOK_SCROLL, "\x55\x48\x89\xcd\x53\x48\x83\xec\x08\xe8\x92\xff\xff\xff\xbe\x01", 16, (void *)hk_scroll },
        { HOOK_TAB_CLOSE, "\x53\x48\x89\xfb\x48\x8b\xbf\xb0\x00\x00\x00\xe8\xd0\x8a\x00\x00", 16, (void *)hk_tab_close },
        { HOOK_TAB_DTOR, "\x48\x8d\x05\xb1\x52\x53\x00\x48\xc7\x87\xb0\x00\x00\x00\x00\x00", 16, (void *)hk_tab_dtor },
        { HOOK_TAB_DTOR_DELETE, "\x48\x8d\x05\x71\x52\x53\x00\x53\x48\x89\xfb\x48\x89\x07\x48\x05", 16, (void *)hk_tab_dtor_delete },
    };
    for (size_t i = 0; i < sizeof hooks / sizeof *hooks; i++)
        if (!in_text(hooks[i].off, hooks[i].n) || memcmp(AT(hooks[i].off), hooks[i].orig, hooks[i].n) != 0) {
            LOG("%#lx 바이트 불일치: 설치 안 함\n", (unsigned long)hooks[i].off);
            return;
        }
    for (size_t i = 0; i < sizeof split_enable / sizeof *split_enable; i++) {
        const struct site *s = &split_enable[i];
        size_t n = strlen(s->orig);
        if (!in_text(s->off, n) ||
            (memcmp(AT(s->off), s->orig, n) != 0 && memcmp(AT(s->off), s->patched, n) != 0)) {
            LOG("%#lx 바이트 불일치: 설치 안 함\n", (unsigned long)s->off);
            return;
        }
    }
    if (!resolve())
        return;

    static const char menu_orig[] = "\x8b\xb5\x90\x00\x00\x00\x48\x89\xc7\xe8\xdd\xe1\x0e\x00";
    struct text_patch patches[sizeof hooks / sizeof *hooks + sizeof split_enable / sizeof *split_enable + 2];
    if (!make_call_patch(&patches[0], SPLIT_MENU_CALL, menu_orig, sizeof menu_orig - 1,
                         hoffice_hwp_split_menu_bridge)) {
        LOG("분할 메뉴 호출 바이트 불일치: 설치 안 함\n");
        return;
    }
    patches[1] = state_patch;
    size_t count = 2;
    for (size_t i = 0; i < sizeof hooks / sizeof *hooks; i++) {
        unsigned char jmp[12] = { 0x48, 0xb8 };   /* movabs $fn, %rax ; jmp *%rax */
        uint64_t fn = (uint64_t)(uintptr_t)hooks[i].fn;
        memcpy(jmp + 2, &fn, 8);
        jmp[10] = 0xff;
        jmp[11] = 0xe0;
        patches[count] = (struct text_patch){ .addr = B + hooks[i].off, .n = sizeof jmp };
        memcpy(patches[count++].bytes, jmp, sizeof jmp);
    }
    for (size_t i = 0; i < sizeof split_enable / sizeof *split_enable; i++) {
        const struct site *s = &split_enable[i];
        size_t n = strlen(s->orig);
        if (memcmp(AT(s->off), s->orig, n) != 0) {
            patches[count] = (struct text_patch){ .addr = B + s->off, .n = n };
            memcpy(patches[count++].bytes, s->orig, n);
        }
    }
    if (!patch_text(patches, count)) {
        LOG("mprotect 실패: 설치 안 함\n");
        return;
    }
    split_ready = 1;
    LOG("설치 완료 (hwp @ %#lx)\n", (unsigned long)B);
}
