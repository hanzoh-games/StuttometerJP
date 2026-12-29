# 配布する zip を作る。
#   py -I -X utf8 tools/pack.py
#
# 入れる物: Stuttometer.exe・lang・説明書・使用条件の文書。
# 文書は、どの Windows のメモ帳でも読めるように、BOM 付きの UTF-8 と CRLF の改行にして入れる。
# 作った後に、zip の中身を読み直して、元と同じかを確かめる。
import hashlib
import io
import json
import pathlib
import re
import struct
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "jp-Release"
OUT = ROOT / "dist"
DOCS = ROOT / "配布する文書"
LANG = ROOT / "source" / "lang"
TOP = "Stuttometer"

# zip に入れる文書。「配布する文書」に、この一覧に無いファイル(書きかけの写しなど)があっても、zip には入れない
DOC_FILES = (
    "使い方.txt",
    "AIに渡すプロンプト.txt",
    "言語ファイルの作り方.txt",
    "使用条件/GPL-3.0.txt",
    "使用条件/nlohmann_json_MIT.txt",
    "使用条件/元のアプリからの変更点.txt",
)


def fail(message: str) -> None:
    print("誤り:", message)
    sys.exit(1)


def as_text_file(path: pathlib.Path) -> bytes:
    text = path.read_text(encoding="utf-8-sig")
    text = text.replace("\r\n", "\n").rstrip("\n") + "\n"
    return b"\xef\xbb\xbf" + text.replace("\n", "\r\n").encode("utf-8")


def imported_dlls(data: bytes) -> list[str]:
    """exe が読み込む部品(DLL)の名前。遅れて読み込む物も含む"""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[pe:pe + 4] != b"PE\0\0":
        fail("exe の形ではない")
    sections = struct.unpack_from("<H", data, pe + 6)[0]
    optional = pe + 24
    if struct.unpack_from("<H", data, optional)[0] != 0x20B:
        fail("64 ビットの exe ではない")
    table = optional + struct.unpack_from("<H", data, pe + 20)[0]
    ranges = []
    for i in range(sections):
        size, rva, raw_size, raw = struct.unpack_from("<IIII", data, table + i * 40 + 8)
        ranges.append((rva, max(size, raw_size), raw))

    def offset(rva: int) -> int:
        for start, size, raw in ranges:
            if start <= rva < start + size:
                return rva - start + raw
        fail("exe の中の場所が分からない")
        return 0

    def name_at(rva: int) -> str:
        at = offset(rva)
        return data[at:data.index(b"\0", at)].decode("ascii").lower()

    names = []
    for directory, step, name_field in ((1, 20, 12), (13, 32, 4)):
        rva = struct.unpack_from("<I", data, optional + 112 + directory * 8)[0]
        if rva == 0:
            continue
        at = offset(rva)
        while True:
            name_rva = struct.unpack_from("<I", data, at + name_field)[0]
            if name_rva == 0:
                break
            names.append(name_at(name_rva))
            at += step
    return sorted(set(names))


def main() -> None:
    version = re.search(r'STUTTOMETER_EDITION_VERSION_STRING\s+"([^"]+)"',
                        (ROOT / "source/include/stuttometer/version.hpp").read_text(encoding="utf-8")).group(1)

    exe = (BUILD / "stuttometer_gui.exe").read_bytes()
    dlls = imported_dlls(exe)
    network = [d for d in dlls if re.match(r"(ws2_32|wsock32|winhttp|wininet|urlmon|iphlpapi|dnsapi|websocket|webservices|rasapi32)", d)]
    print("読み込む部品:", ", ".join(dlls))
    # iphlpapi だけは、通信の遅延を Windows から読む事と、家のルーターに小さな信号を送る事に使う
    if network != ["iphlpapi.dll"]:
        fail("インターネットにつなぐ部品が、決めた物(iphlpapi.dll だけ)と違う: " + ", ".join(network))
    msvc = [d for d in dlls if re.match(r"(msvcp|vcruntime|ucrtbase|api-ms-win-crt)", d)]
    if msvc:
        fail("別に入れてもらう部品が要る: " + ", ".join(msvc))

    # 文書の Version と、変更した事の文書が、ソースの物と同じか
    usage = (DOCS / "使い方.txt").read_text(encoding="utf-8-sig")
    changes = (DOCS / "使用条件" / "元のアプリからの変更点.txt").read_text(encoding="utf-8-sig")
    if f"Version {version}" not in usage.split("\n", 1)[0]:
        fail("使い方.txt の Version が、アプリと違う")
    if f"Version: {version}" not in changes:
        fail("元のアプリからの変更点.txt の Version が、アプリと違う")
    if (ROOT / "source" / "元のアプリからの変更点.txt").read_text(encoding="utf-8-sig") != changes:
        fail("source の 元のアプリからの変更点.txt が、配布する文書と違う")
    if (DOCS / "使用条件" / "GPL-3.0.txt").read_bytes() != (ROOT / "source" / "LICENSE").read_bytes():
        fail("GPL-3.0.txt が、元の LICENSE と違う")

    files: dict[str, bytes] = {f"{TOP}/Stuttometer.exe": exe}
    for name in ("ja.json", "en.json"):
        data = (LANG / name).read_bytes()
        json.loads(data)
        files[f"{TOP}/lang/{name}"] = data
    for name in DOC_FILES:
        if not (DOCS / name).is_file():
            fail(f"文書が足りない: {name}")
        files[f"{TOP}/{name}"] = as_text_file(DOCS / name)
    left = [p.relative_to(DOCS).as_posix() for p in sorted(DOCS.rglob("*")) if p.is_file()]
    left = [name for name in left if name not in DOC_FILES]
    if left:
        print("zip に入れなかったファイル:", "、".join(left))

    OUT.mkdir(parents=True, exist_ok=True)
    target = OUT / f"StuttometerJP_{version}.zip"
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name, data in files.items():
            info = zipfile.ZipInfo(name, date_time=(2026, 12, 29, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            z.writestr(info, data)
    target.write_bytes(buffer.getvalue())

    with zipfile.ZipFile(target) as z:
        if z.testzip() is not None:
            fail("zip が壊れている")
        got = {n: z.read(n) for n in z.namelist()}
        if got != files:
            fail("zip の中身が、元と違う")
        for info in z.infolist():
            if any(ord(c) > 127 for c in info.filename) and not info.flag_bits & 0x800:
                fail("日本語の名前に、UTF-8 の印が付いていない: " + info.filename)
    for name, data in files.items():
        print(f"{len(data):>9,}  {name}")
    print(f"作った物: {target}  {target.stat().st_size:,} バイト")
    print("sha256:", hashlib.sha256(target.read_bytes()).hexdigest())


main()
