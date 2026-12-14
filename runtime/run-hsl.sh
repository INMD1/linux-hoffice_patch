#!/bin/bash
# linux-hoffice 실행 래퍼 (hsl: 한쇼). 환경 설정은 hoffice-env.sh 참고.
. "$(dirname "$(readlink -f "$0")")/hoffice-env.sh"
exec "$HOFFICE_BIN/hsl" "$@"
