/* 한워드(hword): 시스템 입력기(fcitx5/ibus) 조합 수명 주기와 후보창 위치 보정.
 *
 * 경로(정적 분석, DESIGN_T1.md 참고):
 *   Qt QInputMethodEvent → libhsp HspNativeWindow::inputMethodEvent(0x169f50)
 *   → 0x15e080이 WM_IME_COMPOSITION(0x10f)만 SendMessageW로 보냄
 *   → libHncImm 시스템 IME 처리(0x1aa20 → 0x1a050) → HimReport → WM_HNCIME(0x1400)로 엔진에 전달.
 * libhsp는 WM_IME_STARTCOMPOSITION(0x10d)/WM_IME_ENDCOMPOSITION(0x10e)을 보내지 않고,
 * 조합이 비면(BackSpace로 마지막 자모 삭제) lParam=GCS_COMPSTR(8)을 보낸다. libHncImm은 이때
 * "조합 중" 플래그(libHncImm+0x44478)를 내리지 못하고 조합 종료 정리(0x19e10(2)/(4))도 하지 않는다.
 * 또 libhsp ImmNotifyIME(NI_COMPOSITIONSTR, CPS_COMPLETE)(0x15e4a0)는 QInputMethod::reset()을 불러
 * 확정해야 할 조합 글자를 버린다(Qt ibus 플러그인 reset = 버림, commit = 확정).
 * 한글(hwp)은 libCoreEngine(0x765ab0, HimClear 3곳)이 이 경로를 쓰지만 한워드 libHwordApp은
 * 조합 확정/정리 호출이 하나도 없어(윈도우 HwordApp.dll의 HimClear/HimImm*Context/
 * HimSysGetIMEComposition 임포트가 빠짐) 어긋남이 그대로 드러난다.
 *
 * 이 파일이 하는 일(한워드 프로세스에서만, 빌드 ID와 원래 바이트를 모두 확인한 뒤):
 *   A. HspNativeWindow vtable의 inputMethodEvent 슬롯을 감싸 조합 시작/끝에
 *      WM_IME_STARTCOMPOSITION/WM_IME_ENDCOMPOSITION을 보내고, 빈 조합은
 *      WM_IME_COMPOSITION(lParam=0)으로 "조합 취소"를 알린다(윈도우 IMM 순서와 같게).
 *   B. ImmNotifyIME(CPS_COMPLETE)는 QInputMethod::commit(), CPS_CANCEL은 reset()으로 보낸다.
 *   C. inputMethodQuery(Qt::ImCursorRectangle) 슬롯을 감싸, 엔진이 후보창 위치(CFS_EXCLUDE)를
 *      아직 주지 않았으면 캐럿(CreateCaret/SetCaretPos로 기록) 사각형을 돌려주고, 조합 중이 아닐
 *      때 캐럿이 움직이면 QInputMethod::update(ImCursorRectangle)로 입력기에 알린다.
 * 다른 프로세스(hwp/hcl/hsl/hshow)에서는 가로챈 ImmNotifyIME/CreateCaret/SetCaretPos/DestroyCaret이
 * 원래 함수로 그대로 넘어간다. 바이트·vtable 슬롯·RELRO 범위가 하나라도 다르면 아무것도 바꾸지 않는다.
 * HOFFICE_NO_HWORD_IME=1이면 끈다. HOFFICE_DEBUG=1이면 stderr에 기록한다.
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

enum {
    /* Win32 IMM (libhsp 구현 기준) */
    WM_IME_STARTCOMPOSITION = 0x10d,
    WM_IME_ENDCOMPOSITION = 0x10e,
    WM_IME_COMPOSITION = 0x10f,
    NI_COMPOSITIONSTR = 0x15,
    CPS_COMPLETE = 1,
    CPS_CANCEL = 4,
    CFS_EXCLUDE = 0x80,
    QT_IM_CURSOR_RECTANGLE = 2,   /* Qt::ImCursorRectangle */

    /* libhsp 1f286104…: HspNativeWindow */
    HSP_NATIVE_HWND = 0x30,              /* HspNativeWindow::m_hwnd */
    HSP_VT_INPUT_METHOD_EVENT = 0x1fb898, /* vtable 0x1fb700 슬롯 → 0x169f50 */
    HSP_VT_INPUT_METHOD_QUERY = 0x1fb8a0, /* vtable 0x1fb700 슬롯 → 0x16ab70 */
    HSP_INPUT_METHOD_EVENT = 0x169f50,
    HSP_INPUT_METHOD_QUERY = 0x16ab70,
    HSP_IME_SEND = 0x15e080,             /* QInputMethodEvent → WM_IME_COMPOSITION */
    HSP_IMM_NOTIFY = 0x15e4a0,           /* ImmNotifyIME 본체 */

    /* Qt 5.11.3 QInputMethodEvent: QEvent(0x18) 뒤 preedit, attributes, commit, replace_from(0x30), replace_length(0x34) */
    QIME_PREEDIT = 0x18,
    QIME_ATTRIBUTES = 0x20,
    QIME_COMMIT = 0x28,
    QIME_REPLACE_LENGTH = 0x34,   /* int replace_length (setCommitString 0x149f50: mov %ebp,0x34(%rbx)) */
};

static const unsigned char HWORD_BUILD_ID[20] = {
    0x43, 0x77, 0xa4, 0xa5, 0xd6, 0xc2, 0xcb, 0xc1, 0x24, 0x6b,
    0x91, 0x5f, 0x9e, 0x0c, 0xc3, 0x24, 0xfb, 0x5c, 0xd3, 0x6f,
};
static const unsigned char HSP_BUILD_ID[20] = {
    0x1f, 0x28, 0x61, 0x04, 0x54, 0x69, 0xdd, 0x90, 0xca, 0x44,
    0xac, 0x7e, 0x73, 0xd9, 0x0d, 0xf7, 0x33, 0x89, 0x4d, 0x55,
};

typedef struct { int left, top, right, bottom; } RECT32;
typedef struct { int x, y; } POINT32;
typedef struct { unsigned index, style; POINT32 pt; RECT32 area; } CANDIDATEFORM32;
typedef struct { int x1, y1, x2, y2; } QRECT;   /* Qt 5 QRect */

static int enabled, debug, composing;
static uintptr_t hsp, hsp_relro_start, hsp_relro_end;
static void *comp_hwnd;
/* 조합 세대 번호: 조합 시작·종료·취소마다 증가. 동기 SendMessageW/commit()/reset() 안에서
 * 조합이 바뀌었는지(같은 HWND의 새 조합 포함) 돌아온 뒤 확인하는 데 쓴다. */
static uint64_t comp_gen;

/* 캐럿: CreateCaret(hwnd, bmp, w, h)/SetCaretPos(x, y)로 기록(클라이언트 좌표) */
static struct { void *hwnd; int x, y, height, valid; } caret;

static void (*orig_event)(void *, void *);
static void *(*orig_query)(void *, void *, int);
static long (*send_message)(void *, unsigned, unsigned long, long);
static int (*is_window)(void *);
static void *(*imm_get_context)(void *);
static int (*imm_release_context)(void *, void *);
static int (*imm_get_candidate)(void *, unsigned, CANDIDATEFORM32 *);
static void *(*q_input_method)(void);
static void (*q_im_commit)(void *);
static void (*q_im_reset)(void *);
static void (*q_im_update)(void *, int);
static void (*q_variant_rect)(void *, const QRECT *);
static void **q_core_app_self;

#define LOG(...) do { if (debug) fprintf(stderr, "hoffice-hword-ime: " __VA_ARGS__); } while (0)

/* dlsym 결과(void *)를 함수 포인터로 옮긴다(strict-aliasing을 깨는 *(void **)& 캐스트 대신). */
#define LOAD_SYM(fn, handle, name) \
    do { void *sym_ = dlsym(handle, name); memcpy(&(fn), &sym_, sizeof(fn)); } while (0)

/* ---- 빌드 확인 -------------------------------------------------------------- */
static int has_build_id(const struct dl_phdr_info *info, const unsigned char id[20])
{
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_NOTE)
            continue;
        if (ph->p_memsz < ph->p_filesz)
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
                nh.n_descsz == 20 && memcmp(p + namesz, id, 20) == 0)
                return 1;
            p += namesz + descsz;
            len -= namesz + descsz;
        }
    }
    return 0;
}

struct found { int is_hword; uintptr_t hsp, relro_start, relro_end; };

static int find_modules(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    struct found *f = data;
    const char *name = info->dlpi_name;
    if (!name || !*name) {   /* 주 실행 파일 */
        if (has_build_id(info, HWORD_BUILD_ID))
            f->is_hword = 1;
        return 0;
    }
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;
    if (strcmp(base, "libhsp.so") != 0 || !has_build_id(info, HSP_BUILD_ID))
        return 0;
    f->hsp = info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_GNU_RELRO) {
            f->relro_start = info->dlpi_addr + ph->p_vaddr;
            f->relro_end = f->relro_start + ph->p_memsz;
        }
    }
    return 0;
}

/* ---- Qt 자료 읽기(링크 없이) --------------------------------------------------- */
static int qstring_size(const void *ev, size_t off)
{
    const char *d = *(const char *const *)((const char *)ev + off);   /* QArrayData* */
    return d ? *(const int *)(d + 4) : 0;
}

static int qlist_count(const void *ev, size_t off)
{
    const char *d = *(const char *const *)((const char *)ev + off);   /* QListData::Data* */
    return d ? *(const int *)(d + 0xc) - *(const int *)(d + 8) : 0;
}

static void *input_method(void)
{
    return q_core_app_self && *q_core_app_self ? q_input_method() : NULL;
}

/* ---- A. 조합 수명 주기 --------------------------------------------------------- */
static void clear_composition(void)
{
    composing = 0;
    comp_hwnd = NULL;
    comp_gen++;
}

/* 상태를 먼저 비운 뒤 메시지를 보낸다: SendMessageW 안에서 inputMethodEvent/ImmNotifyIME가
 * 재진입해도 같은 조합을 두 번 끝내거나 무한 재귀하지 않는다. 메시지를 처리하는 동안 창이
 * 닫히거나(IsWindow 실패) 새 조합이 시작되면(comp_gen 변경) 남은 메시지는 보내지 않는다. */
static void end_composition(void *hwnd, int cancel)
{
    clear_composition();
    uint64_t my_gen = comp_gen;
    if (!hwnd || !is_window(hwnd))
        return;
    if (cancel) {
        send_message(hwnd, WM_IME_COMPOSITION, 0, 0);   /* libHncImm 0x1a050: 조합 비움 + 보고 */
        if (comp_gen != my_gen || !is_window(hwnd))
            return;
    }
    send_message(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);    /* libHncImm 0x1a550: 플래그 해제 */
}

static void hk_input_method_event(void *self, void *ev)
{
    void *hwnd = *(void **)((char *)self + HSP_NATIVE_HWND);
    if (!hwnd || !ev) {
        orig_event(self, ev);
        return;
    }
    int preedit = qstring_size(ev, QIME_PREEDIT);
    int commit = qstring_size(ev, QIME_COMMIT);
    int replace_len = *(const int *)((const char *)ev + QIME_REPLACE_LENGTH);
    LOG("inputMethodEvent preedit=%d commit=%d replace=%d attrs=%d composing=%d\n",
        preedit, commit, replace_len, qlist_count(ev, QIME_ATTRIBUTES), composing);

    /* 다른 창에서 시작된 조합이 남아 있으면 그 창에서 먼저 끝낸다(이미 닫힌 창이면 상태만 비움).
     * 그 동기 메시지 안에서 현재 창이 닫혔으면 self도 무효이므로 원래 함수를 부르지 않는다. */
    if (composing && comp_hwnd != hwnd) {
        end_composition(comp_hwnd, 1);
        if (!is_window(hwnd))
            return;
    }

    if (!preedit && !commit) {
        /* DeleteSurroundingText(빈 문자열 + 삭제 범위)는 조합 취소가 아니다: 원래 함수로 넘긴다. */
        if (replace_len != 0) {
            orig_event(self, ev);
            return;
        }
        /* 조합 중이면 "조합 취소"로 끝낸다(원래는 lParam=8 → GetCompositionString -1, 플래그 남음).
         * 조합 중이 아니면 원래 함수의 lParam=8 오류 경로를 타지 않고 무시한다. */
        if (composing)
            end_composition(hwnd, 1);
        return;
    }
    if (preedit && !composing) {
        composing = 1;          /* 보내기 전에 상태부터: 재진입 시 START 중복 방지 */
        comp_hwnd = hwnd;
        uint64_t my_gen = ++comp_gen;
        send_message(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
        if (!is_window(hwnd)) {
            if (composing && comp_hwnd == hwnd && comp_gen == my_gen)
                clear_composition();
            return;
        }
        /* START 처리 중 조합이 취소·교체되었으면 이 preedit는 더 이상 유효하지 않다. */
        if (!composing || comp_hwnd != hwnd || comp_gen != my_gen)
            return;
    }
    uint64_t my_gen = comp_gen;
    orig_event(self, ev);   /* 이 뒤로 self는 다시 읽지 않는다(창이 닫혔을 수 있음) */
    /* 확정만 있는 이벤트: 결과 보고 뒤 조합 끝. 확정 처리 중 같은 HWND에서 새 조합이 시작됐으면
     * (comp_gen 변경) 그 조합은 건드리지 않는다. 창이 닫혔으면 상태만 비운다. */
    if (!preedit && composing && comp_hwnd == hwnd && comp_gen == my_gen) {
        if (is_window(hwnd))
            end_composition(hwnd, 0);
        else
            clear_composition();
    }
}

/* ---- B. ImmNotifyIME --------------------------------------------------------- */
int ImmNotifyIME(void *himc, unsigned action, unsigned index, unsigned value)
{
    static int (*real)(void *, unsigned, unsigned, unsigned);
    static int busy;
    if (!real)
        LOAD_SYM(real, RTLD_NEXT, "ImmNotifyIME");
    if (enabled && himc && action == NI_COMPOSITIONSTR && (index == CPS_COMPLETE || index == CPS_CANCEL)) {
        /* commit()/reset()은 동기 inputMethodEvent → HimControl → ImmNotifyIME 재진입을 만든다.
         * 재진입은 여기서 끝낸다: 원래 함수(QInputMethod::reset())로 넘어가면 조합 글자를 버린다. */
        if (busy)
            return 1;
        /* commit()/reset()은 Qt 포커스 대상(focusObject)에 작용한다. 요청한 himc가 지금 조합 중인
         * 창(comp_hwnd)의 것일 때만 처리한다: 포커스가 대화상자 등으로 넘어간 뒤 도착한 이전 창의
         * 지연 요청이 새 입력란의 조합을 확정·버리지 않게 한다. 조합이 없거나 소유가 다르면
         * 할 일이 없으므로 원래 함수(QInputMethod::reset())로도 넘기지 않는다. */
        void *owner = composing ? comp_hwnd : NULL;
        int match = 0;
        if (owner && is_window(owner)) {
            void *ctx = imm_get_context(owner);
            if (ctx) {
                match = ctx == himc;
                imm_release_context(owner, ctx);
            }
        }
        if (!match) {
            LOG("ImmNotifyIME: himc %p가 조합 창 %p 소유가 아님, 무시\n", himc, owner);
            return 1;
        }
        void *im = input_method();
        if (im) {
            LOG("ImmNotifyIME(%s)\n", index == CPS_COMPLETE ? "CPS_COMPLETE→commit" : "CPS_CANCEL→reset");
            uint64_t my_gen = comp_gen;
            busy = 1;
            if (index == CPS_COMPLETE)
                q_im_commit(im);
            else
                q_im_reset(im);
            busy = 0;
            /* 입력기가 reset에 빈 preedit 이벤트를 보내지 않으면 엔진 쪽 조합 상태가 남는다.
             * 호출 전과 같은 조합(같은 창·같은 세대)일 때만 정리한다. */
            if (index == CPS_CANCEL && composing && comp_hwnd == owner && comp_gen == my_gen)
                end_composition(owner, 1);
            return 1;
        }
    }
    return real ? real(himc, action, index, value) : 0;
}

/* ---- C. 후보창 위치 ------------------------------------------------------------ */
int CreateCaret(void *hwnd, void *bitmap, int width, int height)
{
    static int (*real)(void *, void *, int, int);
    if (!real)
        LOAD_SYM(real, RTLD_NEXT, "CreateCaret");
    int r = real ? real(hwnd, bitmap, width, height) : 0;
    if (enabled && r) {
        caret.hwnd = hwnd;
        caret.height = height > 0 ? height : 0;
        caret.valid = 0;
    }
    return r;
}

int DestroyCaret(void)
{
    static int (*real)(void);
    if (!real)
        LOAD_SYM(real, RTLD_NEXT, "DestroyCaret");
    int r = real ? real() : 0;
    if (enabled && r) {
        caret.valid = 0;
        caret.hwnd = NULL;
    }
    return r;
}

/* 엔진이 이 창의 후보창 위치(CFS_EXCLUDE)를 이미 주었는가 */
static int has_candidate_form(void *hwnd, CANDIDATEFORM32 *out)
{
    CANDIDATEFORM32 cf = { 0, 0, { 0, 0 }, { 0, 0, 0, 0 } };
    void *himc = imm_get_context(hwnd);
    if (!himc)
        return 0;
    int ok = imm_get_candidate(himc, 0, &cf) && cf.style == CFS_EXCLUDE;
    imm_release_context(hwnd, himc);
    if (ok && out)
        *out = cf;
    return ok;
}

int SetCaretPos(int x, int y)
{
    static int (*real)(int, int);
    if (!real)
        LOAD_SYM(real, RTLD_NEXT, "SetCaretPos");
    int r = real ? real(x, y) : 0;
    if (enabled && r && caret.hwnd && !is_window(caret.hwnd)) {
        /* DestroyCaret 없이 캐럿 창이 파괴됨: 캐시를 비우고 ImmGetContext(해제된 hwnd+0xc0)를 막는다. */
        caret.valid = 0;
        caret.hwnd = NULL;
        return r;
    }
    if (enabled && r && caret.hwnd && (!caret.valid || caret.x != x || caret.y != y)) {
        caret.x = x;
        caret.y = y;
        caret.valid = 1;
        /* 이 창이 조합 중이고 엔진이 후보창 위치(CFS_EXCLUDE)를 줬으면 그 위치가 우선이라 알리지 않는다. */
        int engine_pos = composing && comp_hwnd == caret.hwnd && has_candidate_form(caret.hwnd, NULL);
        void *im = engine_pos ? NULL : input_method();
        if (im)
            q_im_update(im, QT_IM_CURSOR_RECTANGLE);
    }
    return r;
}

static void *hk_input_method_query(void *ret, void *self, int query)
{
    void *hwnd = *(void **)((char *)self + HSP_NATIVE_HWND);
    if (query != QT_IM_CURSOR_RECTANGLE || !hwnd)
        return orig_query(ret, self, query);

    /* 후보창 좌표는 이 창이 지금 조합 중일 때만 쓴다(다른 창의 지난 CFS_EXCLUDE 값 무시). */
    CANDIDATEFORM32 cf;
    int have_cf = composing && comp_hwnd == hwnd && has_candidate_form(hwnd, &cf);

    QRECT r;
    if (have_cf) {
        /* 엔진이 준 후보창 기준점(캐럿 아래) — 원래 구현과 같은 1x1 사각형 */
        r = (QRECT){ cf.pt.x, cf.pt.y, cf.pt.x, cf.pt.y };
    } else if (caret.valid && caret.hwnd == hwnd) {
        int h = caret.height > 0 ? caret.height : 1;
        r = (QRECT){ caret.x, caret.y, caret.x, caret.y + h - 1 };
    } else {
        return orig_query(ret, self, query);
    }
    q_variant_rect(ret, &r);
    return ret;
}

/* ---- 설치 -------------------------------------------------------------------- */
static int in_relro(uintptr_t slot)
{
    return hsp_relro_start < hsp_relro_end && hsp_relro_end - hsp_relro_start >= sizeof(void *) &&
           slot >= hsp_relro_start && slot <= hsp_relro_end - sizeof(void *) &&
           slot % sizeof(void *) == 0;
}

/* 두 vtable 슬롯을 모두 검증(libhsp PT_GNU_RELRO 안, 원래 값)한 뒤 한 번에 바꾼다.
 * 읽기 전용 복구에 실패하면 원래 값으로 되돌리고 실패 처리하며, 그 복구마저 실패하면
 * 쓰기 가능한 RELRO를 남기지 않도록 프로세스를 끝낸다. */
static int patch_slots(void)
{
    const uintptr_t slot[2] = { hsp + HSP_VT_INPUT_METHOD_EVENT, hsp + HSP_VT_INPUT_METHOD_QUERY };
    const uintptr_t expect[2] = { hsp + HSP_INPUT_METHOD_EVENT, hsp + HSP_INPUT_METHOD_QUERY };
    const uintptr_t fn[2] = { (uintptr_t)hk_input_method_event, (uintptr_t)hk_input_method_query };
    long page = sysconf(_SC_PAGESIZE);
    if (page <= 0 || (page & (page - 1)) != 0)
        return 0;
    for (int i = 0; i < 2; i++) {
        if (!in_relro(slot[i])) {
            LOG("vtable 슬롯 %#lx가 libhsp RELRO 밖\n", (unsigned long)(slot[i] - hsp));
            return 0;
        }
        if (*(const uintptr_t *)slot[i] != expect[i]) {
            LOG("vtable 슬롯 %#lx 값 불일치\n", (unsigned long)(slot[i] - hsp));
            return 0;
        }
    }
    uintptr_t lo = slot[0] < slot[1] ? slot[0] : slot[1];
    uintptr_t hi = (slot[0] > slot[1] ? slot[0] : slot[1]) + sizeof(void *);
    uintptr_t start = lo & ~(uintptr_t)(page - 1);
    size_t len = (size_t)((hi - start + (uintptr_t)page - 1) & ~(uintptr_t)(page - 1));
    if (mprotect((void *)start, len, PROT_READ | PROT_WRITE) != 0)
        return 0;
    for (int i = 0; i < 2; i++)
        *(uintptr_t *)slot[i] = fn[i];
    if (mprotect((void *)start, len, PROT_READ) == 0)   /* RELRO 원상 복구 */
        return 1;
    for (int i = 0; i < 2; i++)
        *(uintptr_t *)slot[i] = expect[i];
    if (mprotect((void *)start, len, PROT_READ) != 0) {
        static const char msg[] = "hoffice-hword-ime: RELRO 읽기 전용 복구 실패, 종료\n";
        if (write(STDERR_FILENO, msg, sizeof msg - 1) < 0) {
            /* 종료 직전이라 무시 */
        }
        _exit(126);
    }
    LOG("RELRO 읽기 전용 복구 실패: 슬롯 되돌림, 설치 안 함\n");
    return 0;
}

static int resolve(void)
{
#define SYM(var, name) do { LOAD_SYM(var, RTLD_DEFAULT, name); \
        if (!(var)) { LOG("심볼 없음: %s\n", name); return 0; } } while (0)
    SYM(send_message, "SendMessageW");
    SYM(is_window, "IsWindow");
    SYM(imm_get_context, "ImmGetContext");
    SYM(imm_release_context, "ImmReleaseContext");
    SYM(imm_get_candidate, "ImmGetCandidateWindow");
    SYM(q_input_method, "_ZN15QGuiApplication11inputMethodEv");
    SYM(q_im_commit, "_ZN12QInputMethod6commitEv");
    SYM(q_im_reset, "_ZN12QInputMethod5resetEv");
    SYM(q_im_update, "_ZN12QInputMethod6updateE6QFlagsIN2Qt16InputMethodQueryEE");
    SYM(q_variant_rect, "_ZN8QVariantC1ERK5QRect");
    SYM(q_core_app_self, "_ZN16QCoreApplication4selfE");
#undef SYM
    return 1;
}

__attribute__((visibility("hidden"))) void hoffice_hword_ime_init(void)
{
    static int initialized;
    if (initialized)
        return;   /* 생성자와 통합 모듈 양쪽에서 불려도 한 번만 */
    initialized = 1;
    const char *off = getenv("HOFFICE_NO_HWORD_IME");
    struct found f = { 0, 0, 0, 0 };
    debug = getenv("HOFFICE_DEBUG") != NULL;
    dl_iterate_phdr(find_modules, &f);
    if (!f.is_hword)
        return;   /* 한워드가 아니거나 다른 빌드: 가로챈 함수는 그대로 통과 */
    if (off && *off && strcmp(off, "0") != 0) {
        LOG("HOFFICE_NO_HWORD_IME: 끔\n");
        return;
    }
    hsp = f.hsp;
    hsp_relro_start = f.relro_start;
    hsp_relro_end = f.relro_end;
    static const unsigned char event_orig[] = { 0x48, 0x8b, 0x7f, 0x30, 0x48, 0x85, 0xff, 0x74, 0x07,
                                                0xe9, 0x22, 0x41, 0xff, 0xff };
    static const unsigned char query_orig[] = { 0x41, 0x54, 0x49, 0x89, 0xf4, 0x55, 0x48, 0x89, 0xfd,
                                                0x53, 0x89, 0xd3, 0x48, 0x83, 0xec, 0x30 };
    static const unsigned char send_orig[] = { 0x48, 0x85, 0xff, 0x0f, 0x84, 0x97, 0x00, 0x00, 0x00,
                                               0x41, 0x55, 0x41, 0x54, 0x55, 0x53, 0x31, 0xdb };
    static const unsigned char notify_orig[] = { 0x83, 0xfe, 0x15, 0x0f, 0x94, 0xc1, 0x83, 0xfa, 0x01,
                                                 0x0f, 0x94, 0xc0, 0x84, 0xc1 };
    if (!hsp ||
        memcmp((void *)(hsp + HSP_INPUT_METHOD_EVENT), event_orig, sizeof event_orig) != 0 ||
        memcmp((void *)(hsp + HSP_INPUT_METHOD_QUERY), query_orig, sizeof query_orig) != 0 ||
        memcmp((void *)(hsp + HSP_IME_SEND), send_orig, sizeof send_orig) != 0 ||
        memcmp((void *)(hsp + HSP_IMM_NOTIFY), notify_orig, sizeof notify_orig) != 0) {
        LOG("libhsp 빌드 불일치: 설치 안 함\n");
        return;
    }
    if (!resolve())
        return;
    orig_event = (void (*)(void *, void *))(hsp + HSP_INPUT_METHOD_EVENT);
    orig_query = (void *(*)(void *, void *, int))(hsp + HSP_INPUT_METHOD_QUERY);
    if (!patch_slots()) {
        LOG("vtable 슬롯 교체 실패: 설치 안 함\n");
        return;
    }
    enabled = 1;
    LOG("설치 완료 (libhsp @ %#lx)\n", (unsigned long)hsp);
}

/* 통합(T5) 전에는 단독 생성자로 동작한다. libhoffice-compat.so에 합칠 때도 그대로 쓸 수 있다
 * (한워드가 아니면 즉시 돌아간다). */
__attribute__((constructor)) static void hword_ime_ctor(void)
{
    hoffice_hword_ime_init();
}
