"""사용자가 제공한 한컴오피스 2022 Beta .deb에 호환 패치를 적용한다."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parent
RUNTIME = TOOLS.parent / "runtime"
sys.path.insert(0, str(TOOLS))  # patch.sh에서 Python 격리 모드로 실행한다.
import binaries
import ux

VERSION = "11.20.0.1520"
PATCH_VERSION = VERSION + "+local1"
SOURCE_SIZE = 1_378_090_956
SOURCE_SHA256 = "1ecb2f82e915b49706d1f5f6d206f8bd4a9384fda2bd56798c94046865fe5730"
BIN = Path("opt/hnc/hoffice11/Bin")
APPS = ("hwp", "hword", "hcl", "hsl")
DOCX = "application/vnd.openxmlformats-officedocument.wordprocessingml.document"


def verify(source, snapshot=None):
    if source.suffix.lower() != ".deb" or not source.is_file():
        raise ValueError(f"직접 보유한 원본 .deb 파일을 지정하세요 ({source})")
    if source.stat().st_size != SOURCE_SIZE:
        raise ValueError(f"hoffice {VERSION} amd64 원본과 파일 크기가 다릅니다")
    # 검증한 내용과 압축을 풀 파일이 항상 같도록 읽는 동안 전용 임시 사본을 만든다.
    digest = hashlib.sha256()
    with source.open("rb") as data:
        while block := data.read(1024 * 1024):
            digest.update(block)
            if snapshot is not None:
                snapshot.write(block)
    if digest.hexdigest() != SOURCE_SHA256:
        raise ValueError(f"hoffice {VERSION} amd64 원본과 SHA-256이 다릅니다.\n"
                         f"입력 SHA-256  {digest.hexdigest()}")
    print(f"원본 확인 완료  hoffice {VERSION} amd64", flush=True)


def install_launchers(stage):
    bin_dir = stage / BIN
    for script in ("hoffice-env.sh", *(f"run-{app}.sh" for app in APPS)):
        shutil.copyfile(RUNTIME / script, bin_dir / script)
        (bin_dir / script).chmod(0o755)
    for app in APPS:
        path = stage / f"usr/share/applications/hoffice11-{app}.desktop"
        text = path.read_text(encoding="utf-8")
        operand = "%F" if app == "hword" else "%f"
        text = text.replace(f"Exec=/{BIN}/{app} %f", f"Exec=/{BIN}/run-{app}.sh {operand}")
        if app == "hword":
            text = text.replace("MimeType=", f"MimeType={DOCX};", 1)
        path.write_text(text, encoding="utf-8")


def build_compat(bin_dir):
    target = bin_dir / "lib/libhoffice-compat.so"
    target.parent.mkdir(exist_ok=True)
    modules = ("compat", "filecache", "splitview", "picture-drop", "workspace",
               "clipboard-image", "hword-ime", "hword-picture-drop", "hword-workspace")
    sources = [TOOLS / "compat" / f"hoffice-{name}.c" for name in modules]
    subprocess.run(["gcc", "-shared", "-fPIC", "-O2", "-Wall", "-pthread",
                    "-Wl,--no-as-needed", f"-Wl,-soname,{target.name}",
                    "-o", target, *sources, "-ldl", "-l:libasound.so.2"], check=True)
    subprocess.run(["strip", "--strip-unneeded", target], check=True)


def update_metadata(stage):
    metadata = stage / "DEBIAN"
    shutil.copyfile(RUNTIME / "postinst", metadata / "postinst")
    (metadata / "postinst").chmod(0o755)
    # 원본의 파일과 새로 생긴 실행 스크립트 및 모듈을 모두 포함한다.
    files = (p for root in ("opt", "usr") for p in (stage / root).rglob("*")
             if not p.is_symlink() and p.is_file())
    with (metadata / "md5sums").open("w", encoding="utf-8") as sums:
        for path in sorted(files):
            digest = hashlib.md5(usedforsecurity=False)
            with path.open("rb") as src:
                while chunk := src.read(1024 * 1024):
                    digest.update(chunk)
            sums.write(f"{digest.hexdigest()}  {path.relative_to(stage)}\n")
    sizes = subprocess.check_output(["du", "-sk", "--apparent-size", "opt", "usr"],
                                    cwd=stage, text=True)
    size_kb = sum(int(line.split()[0]) for line in sizes.splitlines())
    control = metadata / "control"
    fields = control.read_text(encoding="utf-8").splitlines()
    changes = {"Version": PATCH_VERSION, "Installed-Size": size_kb,
               "Description": "Office document editor for Linux (local compatibility patch)"}
    for index, line in enumerate(fields):
        key = line.partition(":")[0]
        if key in changes:
            fields[index] = f"{key}: {changes[key]}"
    # linux-hoffice와 설치 경로가 같으므로 두 패키지의 동시 설치를 방지한다.
    fields[fields.index("Depends: libglu1")] = (RUNTIME / "dependencies").read_text().strip()
    control.write_text("\n".join(fields) + "\n", encoding="utf-8")


def patch(source, output):
    if output.suffix.lower() != ".deb":
        raise ValueError("출력 파일명은 .deb로 끝나야 합니다")
    if output.exists() or output.is_symlink():
        raise ValueError(f"원본이나 기존 파일을 덮어쓸 수 없습니다 ({output})")
    if not output.parent.is_dir():
        raise ValueError(f"출력 폴더가 없습니다 ({output.parent})")
    for command in ("dpkg-deb", "gcc", "as", "ld", "strip", "du"):
        if not shutil.which(command):
            raise ValueError(f"{command} 명령을 찾을 수 없습니다. README의 준비 항목을 확인하세요")

    with tempfile.TemporaryDirectory(prefix="hoffice-patch-") as work:
        archive = Path(work) / "source.deb"
        stage = Path(work) / "package"
        with archive.open("xb") as snapshot:
            verify(source, snapshot)
        print("원본 패키지 압축 해제 중", flush=True)
        subprocess.run(["dpkg-deb", "--raw-extract", archive, stage], check=True)
        archive.unlink()
        binaries.patch(stage / BIN)
        ux.patch(stage / BIN)
        install_launchers(stage)
        print("호환 모듈 컴파일 및 패키지 정보 갱신 중", flush=True)
        build_compat(stage / BIN)
        update_metadata(stage)

        # 출력 디렉터리에서 패키지가 완성된 뒤에만 최종 이름을 만든다.
        # link는 작업 도중 같은 이름의 파일이 생겼더라도 덮어쓰지 않는다.
        with tempfile.TemporaryDirectory(prefix=".hoffice-", dir=output.parent) as tmp:
            result = Path(tmp) / "patched.deb"
            subprocess.run(["dpkg-deb", "--root-owner-group", "-Zzstd", "-z3",
                            "--threads-max=2", "--build", stage, result], check=True)
            result.chmod(0o644)
            os.link(result, output)
    print(f"패치 완료  {output.absolute()}")


def main():
    parser = argparse.ArgumentParser(prog="patch.sh", description=__doc__)
    parser.add_argument("source", type=Path, metavar="원본.deb",
                        help=f"직접 보유한 hoffice {VERSION} amd64 원본 파일")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("-o", "--output", type=Path, metavar="결과.deb",
                      help="새로 만들 파일 경로 (기본값은 원본 폴더)")
    mode.add_argument("--check", action="store_true", help="원본 SHA-256만 검사하고 종료")
    args = parser.parse_args()
    try:
        if args.check:
            verify(args.source)
        else:
            output = args.output or args.source.parent / f"hoffice_{PATCH_VERSION}_amd64.deb"
            patch(args.source, output)
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.exit(1, f"오류  {error}\n")


if __name__ == "__main__":
    main()
