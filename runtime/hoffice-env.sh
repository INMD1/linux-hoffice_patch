#!/bin/bash
# HOffice 11 공통 실행 환경. run-*.sh에서 source한 뒤 HOFFICE_BIN의 바이너리를 exec한다.
# 설치 위치에 의존하지 않도록 이 스크립트의 실제 경로에서 Bin 디렉터리를 계산한다.
HOFFICE_BIN="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"

# 제공된 원본 패키지의 Qt 5.11.3과 플러그인을 함께 사용한다.
export LD_LIBRARY_PATH="$HOFFICE_BIN/qt/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QT_PLUGIN_PATH="$HOFFICE_BIN/qt/plugins"

# 호환 shim: 한셀 글꼴 목록 심볼 누락 우회 + ALSA(libasound) 심볼 공급 + 클립보드 조회 캐시
# + 네트워크(FUSE/gvfs) 문서 읽기 캐시(HOFFICE_FILE_CACHE=0으로 끔)
# + 한글 창 나누기(HOFFICE_NO_SPLITVIEW=1로 끔)
# + 한글·한워드에서 다른 앱의 그림 붙여넣기(HOFFICE_NO_CLIPBOARD_IMAGE=1로 끔)
# + 한워드 입력기 조합·후보창 위치 보정(HOFFICE_NO_HWORD_IME=1로 끔)
# + 한워드 그림 파일 끌어놓기 삽입(HOFFICE_NO_HWORD_PICTURE_DROP=1로 끔)
# + 한워드 작업 창 '+' 빠른 열기(HOFFICE_NO_HWORD_WORKSPACE=1로 끔).
# 자세한 내용은 저장소의 tools/compat/hoffice-compat.c 참고.
if [ -f "$HOFFICE_BIN/lib/libhoffice-compat.so" ]; then
    export LD_PRELOAD="$HOFFICE_BIN/lib/libhoffice-compat.so${LD_PRELOAD:+:$LD_PRELOAD}"
fi

# xcb(X11) 백엔드 강제: 한컴은 X11에서만 타이틀바/창 크기 조절을 지원한다.
# Wayland 기본값에서는 "Unsupported platform" 경고와 창 크기 조절 불능이 나타난다.
export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-xcb}"

# QtWebEngine 샌드박스 비활성화: setuid chrome-sandbox 헬퍼가 없어 렌더
# 프로세스가 실패하면 GUI 스레드가 블록되어 마우스/키보드 입력 딜레이가 발생한다.
export QTWEBENGINE_DISABLE_SANDBOX="${QTWEBENGINE_DISABLE_SANDBOX:-1}"

# 입력기: 번들 Qt 5.11.3에는 ibus/compose/qtvirtualkeyboard 입력 플러그인만 있다.
# 그 밖의 값(fcitx, fcitx5, nimf, wayland 등)은 플러그인을 찾지 못해 compose로
# 떨어지고 한글 입력이 불가능하므로 ibus 프로토콜로 연결한다.
# fcitx5는 IBus 호환 프런트엔드(ibusfrontend, 기본 활성)로 이 연결을 받는다.
case "${QT_IM_MODULE:-}" in
    ibus|compose|qtvirtualkeyboard) ;;
    *) export QT_IM_MODULE=ibus ;;
esac

# ibus 연결 경로 두 가지:
# 1) 기존 방식: ~/.config/ibus/bus/<machine-id>-unix-<display> 주소 파일로 IBus 버스에 붙는다.
#    단, Qt 5.11 ibus 플러그인은 PATH에 ibus-daemon이 없으면 스스로 무효 처리하고 compose로
#    떨어진다(연결 시도도 없음). fcitx5만 쓰려고 ibus 패키지를 지우면 한/영 전환이 안 되는 원인.
# 2) portal 방식: IBUS_USE_PORTAL=1이면 ibus-daemon 검사 없이 세션 버스의
#    org.freedesktop.portal.IBus로 붙는다. fcitx5 ibusfrontend가 이 이름도 제공한다.
# 1)은 ibus-daemon이 PATH에 있고, 이 사용자의 ibus-daemon이 실행 중이며, Qt 플러그인이 읽는
# 주소 파일($XDG_CONFIG_HOME 또는 ~/.config/ibus/bus/<machine-id>-<host>-<display>)이 있고
# 그 안의 IBUS_DAEMON_PID가 살아 있을 때만 쓴다. 하나라도 아니면(ibus 패키지만 남고 fcitx5만
# 실행 중, GNOME Wayland의 ibus가 wayland-0 이름으로만 주소 파일을 쓴 경우, 지난 세션의 stale
# 파일 등) 2)로 연결한다. ibus 자체도 org.freedesktop.portal.IBus(ibus-portal)를 제공한다.
# 사용자가 IBUS_USE_PORTAL을 이미 지정했으면 그 값을 따른다.
hoffice_ibus_bus_usable() {
    command -v ibus-daemon >/dev/null 2>&1 || return 1
    if command -v pgrep >/dev/null 2>&1; then
        pgrep -u "$(id -u)" -x ibus-daemon >/dev/null 2>&1 || return 1
    fi
    local id="" f display host=unix num=0 rest pid="" addr=""
    for f in /var/lib/dbus/machine-id /etc/machine-id; do
        [ -r "$f" ] || continue
        read -r id < "$f" || :
        [ -n "$id" ] && break
    done
    [ -n "$id" ] || return 1
    # Qt 5.11 QIBusPlatformInputContext의 주소 파일 이름 규칙(DISPLAY=host:num.screen)
    display="${DISPLAY:-}"
    [ -n "$display" ] || return 1
    case "$display" in
        ?*:*) host="${display%%:*}" ;;
    esac
    case "$display" in
        *:*) rest="${display#*:}"; num="${rest%%.*}" ;;
        *) num="${display%%.*}" ;;
    esac
    [ -n "$host" ] && [ -n "$num" ] || return 1
    case "$host$num" in */*) return 1 ;; esac
    f="${XDG_CONFIG_HOME:-$HOME/.config}"
    case "$f" in /*) ;; *) f="$HOME/.config" ;; esac
    f="$f/ibus/bus/$id-$host-$num"
    # 일반 파일만 읽는다(FIFO 등이면 read가 작성자를 기다리며 실행이 멈춘다).
    [ -f "$f" ] && [ -r "$f" ] || return 1
    # 파일 전체를 읽어 IBUS_ADDRESS와 IBUS_DAEMON_PID를 모두 찾는다(마지막 값이 우선).
    # Qt 플러그인은 빈 주소를 거부하므로 둘 다 있어야 버스 모드를 쓴다.
    while IFS= read -r rest || [ -n "$rest" ]; do
        case "$rest" in
            IBUS_ADDRESS=*) addr="${rest#IBUS_ADDRESS=}" ;;
            IBUS_DAEMON_PID=*) pid="${rest#IBUS_DAEMON_PID=}" ;;
        esac
    done < "$f"
    [ -n "$addr" ] || return 1
    # 양의 10진 정수만(0, 앞자리 0, 부호, 공백 차단). PID 재사용 오탐을 막기 위해
    # /proc/<pid>/comm이 읽히면 정확히 ibus-daemon이어야 한다.
    case "$pid" in ''|0*|*[!0-9]*) return 1 ;; esac
    [ "$pid" -gt 0 ] 2>/dev/null || return 1
    kill -0 "$pid" 2>/dev/null || return 1
    if [ -r "/proc/$pid/comm" ]; then
        rest=""
        read -r rest < "/proc/$pid/comm" || :
        [ "$rest" = ibus-daemon ] || return 1
    fi
    return 0
}
if [ "$QT_IM_MODULE" = ibus ] && [ -z "${IBUS_USE_PORTAL+x}" ] && ! hoffice_ibus_bus_usable; then
    export IBUS_USE_PORTAL=1
fi
unset -f hoffice_ibus_bus_usable
