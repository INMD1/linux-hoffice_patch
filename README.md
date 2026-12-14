# hoffice_patch

한컴오피스 2022 Beta 리눅스판에 호환 패치를 적용해 로컬 설치용 `.deb`를 만듭니다. **사용자가 직접 보유한 원본 패키지가 필요합니다.** 프로그램, 사전, 글꼴, Qt 등은 모두 그 파일에서 읽습니다. 네트워크에서 받거나 설치된 프로그램을 찾아 쓰지 않습니다.

## 준비

- Linux x86-64, Bash, Python 3.9 이상, GCC와 C 개발 헤더, GNU binutils, coreutils, `-Zzstd`와 `--threads-max`를 지원하는 `dpkg-deb`, `libasound.so.2`가 필요합니다.
- 패치에는 관리자 권한이 필요 없습니다. 임시 폴더와 출력 폴더가 같은 디스크라면 여유 공간 약 6 GB를 권장합니다. 임시 공간이 부족하면 `TMPDIR`을 여유 있는 디렉터리로 지정하세요.
- 실행 대상은 시스템 OpenSSL 3과 X11 또는 XWayland가 있는 환경입니다.

## 사용법

`hoffice_patch` 폴더에서 실행합니다. 아래 경로는 예시입니다.

```bash
deb="$HOME/다운로드/hoffice_11.20.0.1520_amd64.deb" (예시)
./patch.sh --check "$deb"
./patch.sh "$deb"
```

`--check`는 원본 파일만 검사합니다. 패치 명령도 같은 검사를 수행합니다. 출력은 원본과 같은 폴더의 `hoffice_11.20.0.1520+local1_amd64.deb`입니다. 이미 존재하는 파일은 덮어쓰지 않습니다. 새 경로를 지정하려면 다음처럼 실행하세요.

```bash
./patch.sh "$deb" -o "$HOME/다운로드/hoffice-patched.deb"
```

원본은 읽기 전용으로 열고 임시 복사본에만 패치를 적용합니다. 이 명령은 패키지를 설치하거나 제거하지 않습니다. 결과물의 패키지명은 `hoffice`입니다. 기존 `linux-hoffice`와 설치 경로가 같아 두 패키지를 동시에 설치할 수 없습니다. 설치를 진행할 경우 패키지 관리자가 제시하는 변경 사항을 확인하세요.

## 적용 내용

- 한글의 창 나누기, 표 크기 안내선, 작업 창 메뉴 및 그림 삽입
- 한워드의 DOCX 표 처리, 한글 입력, 그림 붙여넣기와 끌어놓기, 작업 창 및 문서 정보 단축키
- 한셀 글꼴 목록과 수식 편집기, 미디어 재생, 클립보드 및 네트워크 파일 읽기 호환성
- 원본에 들어 있는 Qt 5.11.3과 입력기 설정을 사용하는 실행 스크립트 4종
- 한워드가 시스템의 `libssl.so.3`과 `libcrypto.so.3`을 사용하도록 연결

`tools/binaries.py`에서 대상 파일 7개의 변경 전후 해시를 검사하고, `tools/ux.py`에서 메뉴와 단축키를 수정합니다. `tools/compat/`의 C 소스는 패치할 때 컴파일합니다. `runtime/`에는 실행 스크립트와 패키지 설정만 있습니다.

## 테스트

```bash
python3 tools/test_patch.py
./tools/test-filecache.sh
python3 tools/test_patch.py "$deb"
```

마지막 명령은 임시 폴더에서 패키지를 만들고 체크섬과 실행 경로를 검사합니다. Xvfb에서 한워드로 DOCX 두 개를 여는 테스트도 수행하므로 `xvfb-run`, `xauth`, `dbus-run-session`, `xwininfo`와 앱 실행에 필요한 라이브러리가 있어야 합니다.
