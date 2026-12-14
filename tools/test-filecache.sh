#!/bin/bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

gcc -Wall -Wextra -Werror -O2 -D_FORTIFY_SOURCE=2 -Wl,--export-dynamic \
    -o "$tmp/test" "$root/tools/tests/filecache.c"
gcc -Wall -Wextra -Werror -O2 -shared -fPIC -pthread \
    -o "$tmp/cache.so" "$root/tools/compat/hoffice-filecache.c" -ldl

cd "$tmp"
ulimit -v 96000   # 96MiB 파일의 모든 블록을 동시에 캐시하면 실패해야 한다.
HOFFICE_FILE_CACHE=0 LD_PRELOAD="$tmp/cache.so" ./test
HOFFICE_FILE_CACHE=all EXPECT_CACHE=1 LD_PRELOAD="$tmp/cache.so" ./test
