"""지원하는 HOffice 11 amd64 빌드의 변경 전후 SHA-256을 확인한다."""
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile

ASM = Path(__file__).resolve().parent / "asm"


def assemble(source, entry, address):
    with tempfile.TemporaryDirectory() as temp:
        obj, raw = Path(temp) / "patch.o", Path(temp) / "patch.bin"
        subprocess.run(["as", "--64", "-o", obj, ASM / source], check=True)
        subprocess.run(["ld", "-Ttext", hex(address), "-e", entry,
                        "--oformat", "binary", "-o", raw, obj], check=True)
        return raw.read_bytes()


def webengine(data):
    # 이 빌드의 PT_GNU_STACK에서 PF_X만 해제한다.
    data[0x194] &= ~1


def math_editor(data):
    # DT_NEEDED에서 사용하지 않는 시스템 ICU 63 참조를 번들 ICU 56으로 연결한다.
    for offset in (0xAA61, 0xAA70):
        data[offset:offset + 2] = b"56"


def table_guide(data):
    # 화면을 다시 그릴 때 기존 핸들 표시 조건에 표 크기 조절을 포함한다.
    site, entry = 0x386EF4, 0xBC8AD8
    code = assemble("hwp-table-guide.s", "table_guide", entry)
    end = entry + len(code)
    if not code or end > 0xBC9000 or any(data[entry:end]):
        raise ValueError("표 안내선 코드 공간 부족")
    data[entry:end] = code
    struct.pack_into("<QQ", data, 0x98, end, end)
    data[site:site + 6] = b"\xe8" + struct.pack("<i", entry - site - 5) + b"\x90"


def hsp(data):
    # GetDC/ReleaseDC의 화면 변경 감지에 전체 화면 MD5 대신 hash4를 사용한다.
    site, entry = 0x169FE0, 0x1F4960
    call = assemble("hsp-dc-image-hash.s", "f", site)
    code = assemble("hsp-hash4.s", "hash4", entry)
    data[site:site + 112] = call.ljust(112, b"\xcc")
    data[entry:entry + len(code)] = code
    struct.pack_into("<QQ", data, 0x98, 0x1F49F0, 0x1F49F0)

    # X11 PRIMARY 대신 CLIPBOARD만 사용하고 변경 알림도 같은 대상에 맞춘다.
    for offset in (0x15926B, 0x159331, 0x159502, 0x15A42B):
        data[offset + 1] = 0
    data[0x158EDA:0x158EDA + 16] = b"\x90" * 16
    data[0x18A0F8:0x18A0F8 + 5] = bytes.fromhex("e91319feff")
    data[0x18A110:0x18A110 + 5] = bytes.fromhex("e9db18feff")


def hwp(data):
    # 분할 모듈이 로드되지 않았을 때 빈 보기의 스크롤로 종료되지 않게 한다.
    data[0x3E9D09:0x3E9D0B] = bytes.fromhex("31ed")
    data[0x3E9EB2:0x3E9EB5] = bytes.fromhex("4531ff")
    data[0x3E9EC4:0x3E9EC7] = bytes.fromhex("4584ff")
    for offset, target in ((0x2D6470, 0x217D), (0x2D6490, 0x216D)):
        code = bytes.fromhex("4885ff740e488b7f484885ff7405e9") + struct.pack("<i", target) + b"\xc3"
        data[offset:offset + 32] = code.ljust(32, b"\x90")
    data[0x68F918:0x68F918 + 28] = "IDC_HwpTaskWnd".encode("utf-16le")


def hword(data):
    data[0x626A98:0x626A98 + 28] = "IDC_HwdTaskWnd".encode("utf-16le")


def hword_app(data):
    # DOCX 표에서 조건부 서식이 없거나 행 서식이 비어 있으면 기본 서식을 쓴다.
    data[0xE1B1CD:0xE1B1CD + 6] = bytes.fromhex("0f83e0010000")
    data[0xE1D42E:0xE1D42E + 5] = bytes.fromhex("e98d040000")
    data[0xE1D43F:0xE1D43F + 6] = bytes.fromhex("0f847b040000")

    # 이 빌드가 가져오는 EVP 및 SHA 함수 24개는 모두 OpenSSL 3에 있다.
    # .dynstr의 DT_NEEDED 이름 및 .gnu.version_r의 버전 이름과 ELF 해시를 맞춘다.
    data[0x27B64:0x27B64 + 13] = b"libssl.so.3\0\0"
    data[0x1758F:0x1758F + 16] = b"libcrypto.so.3\0\0"
    data[0x17581:0x17581 + 13] = b"OPENSSL_3.0.0"
    struct.pack_into("<I", data, 0x2A404, 0x06702B20)  # elf_hash("OPENSSL_3.0.0")


# (파일명, 패치 함수, 패치 전 SHA-256, 패치 후 SHA-256)
PATCHES = (
    ("qt/lib/libQt5WebEngineCore.so.5.11.3", webengine,
     "f3fe15bf0f7ae2cb8cd965d53243f1d7355b95f49cf4cd67c600afde81259d3f",
     "afab79105f74b8116340b7f5b69b8af9c32b23dfa79b7f41dca7e14557b95a34"),
    ("libMathEditorNative.so", math_editor,
     "23447ea1a5d7c57e65c298f4971144c3a1b402c4e44da044e23a508925dce5f3",
     "69786104191e6b94477a48345e7ceaf18d519477ad8bdceb208407bdb3af6077"),
    ("libCoreEngine.so", table_guide,
     "f10fd5eb6515648490410f937dd545a6a85b01483847831e80ab1944ef26844b",
     "66f180b59b824d9e3d95d42a040b1575148194294b665215c3a7bc3cc3b80b0e"),
    ("libhsp.so", hsp,
     "fd430be6b2c894719b09d8604d11a409645f138347103f184d779418b0cbae77",
     "f4ad6022e3e61ce1d9f1443994292a9fa3b5b13b1ca51f327448fe9a57d9f2c4"),
    ("hwp", hwp,
     "88e82922c27c734ca05380ef618a2e61622d291d3deac72fca61dedaba36bc89",
     "bd7b1b129ef4089c0a2099278b24dfca5f2ec43b425dba5e0f59280cb6381e37"),
    ("hword", hword,
     "55876ea7d0c20e73d936af11cc3623c418acb09d61bde5bfeecafa1da7a9b5cb",
     "64312ae5d19c30e35a5ca0121a3a2ab3e136759e939d2a66ed5ba527ee69271a"),
    ("libHwordApp.so", hword_app,
     "e8523db3ae977771dddc8fbc5ac03c1a3410b28629e4136d31583a31c3806d50",
     "770b80ba424af65871b5f0d5e86057aa17a9b1d0288c6086a90fcfb6e60cf9bf"),
)


def patch(bin_dir):
    for name, transform, before, after in PATCHES:
        path = bin_dir / name
        data = bytearray(path.read_bytes())
        digest = hashlib.sha256(data).hexdigest()
        if digest == after:
            print(f"  {name}  기존 패치 확인")
            continue
        if digest != before:
            raise ValueError(f"{name}의 SHA-256이 지원 빌드와 다릅니다 ({digest})")
        transform(data)
        if hashlib.sha256(data).hexdigest() != after:
            raise ValueError(f"{name} 패치 결과 검증 실패")
        path.write_bytes(data)
        print(f"  {name}  패치 완료")
