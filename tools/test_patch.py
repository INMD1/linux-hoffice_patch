"""CLI 입력 제한 및 사용자 제공 패키지를 사용한 통합 테스트."""
from pathlib import Path
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parent
PATCH = TOOLS.parent / "patch.sh"


def rejected(*args):
    result = subprocess.run([PATCH, *args], capture_output=True, text=True)
    if not result.returncode or "Traceback" in result.stderr:
        raise SystemExit(f"패치 입력 검사 실패 {args} {result.stderr}")


def test_inputs(temp):
    invalid = temp / "원본 아님.deb"
    invalid.write_bytes(b"invalid")
    existing = temp / "existing.deb"
    existing.write_bytes(b"keep")
    rejected()
    rejected(temp)
    rejected(temp / "missing.deb")
    rejected(invalid)
    rejected("--check", invalid)
    rejected(invalid, "-o", existing)
    rejected(invalid, "-o", invalid)
    assert invalid.read_bytes() == b"invalid" and existing.read_bytes() == b"keep"
    assert set(temp.iterdir()) == {invalid, existing}
    print("입력 제한 및 기존 파일 보존 확인", flush=True)


def test_deb(source, temp):
    # 기본 출력 경로도 격리하기 위해 원본은 링크로만 참조한다.
    original = temp / "보유한 파일.deb"
    original.symlink_to(source.resolve(strict=True))
    subprocess.run([PATCH, "--check", original], check=True)
    subprocess.run([PATCH, original], check=True)
    result = temp / "hoffice_11.20.0.1520+local1_amd64.deb"
    assert result.is_file()
    rejected(original, "-o", result)
    rejected("--check", result)
    stage = temp / "result"
    subprocess.run(["dpkg-deb", "--raw-extract", result, stage], check=True)
    subprocess.run(["md5sum", "--check", "--quiet", "DEBIAN/md5sums"], cwd=stage, check=True)
    bin_dir = stage / "opt/hnc/hoffice11/Bin"
    for app in ("hwp", "hword", "hcl", "hsl"):
        desktop = stage / f"usr/share/applications/hoffice11-{app}.desktop"
        operand = "%F" if app == "hword" else "%f"
        assert f"Exec=/opt/hnc/hoffice11/Bin/run-{app}.sh {operand}" in desktop.read_text()
        assert (bin_dir / f"run-{app}.sh").stat().st_mode & 0o111
    assert b"libcrypto.so.3\0" in (bin_dir / "libHwordApp.so").read_bytes()
    print("패키지 체크섬과 실행 경로 확인", flush=True)
    subprocess.run([TOOLS / "test-hword-launch.sh", bin_dir], check=True)
    subprocess.run([PATCH, "--check", original], check=True)


if __name__ == "__main__":
    if len(sys.argv) > 2:
        raise SystemExit("사용법  python3 tools/test_patch.py [원본.deb]")
    with tempfile.TemporaryDirectory() as directory:
        test_inputs(Path(directory))
        if len(sys.argv) == 2:
            test_deb(Path(sys.argv[1]), Path(directory))
