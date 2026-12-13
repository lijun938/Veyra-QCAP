# SPDX-License-Identifier: GPL-3.0-only
"""Generate a file delta against audited LocalizationPlus portable ZIPs."""
import argparse
import hashlib
import json
from pathlib import Path
import re
from zipfile import ZipFile, ZIP_DEFLATED

from apply_portable_delta import IDENTITY, LEGACY_IDENTITY, SCHEMA, allowed, digest, safe_path

INSTALLER = Path(__file__).with_name("apply_portable_delta.py")
PLAYER = "app/veyra_qml_ui.exe"

LAUNCHER = r"""@echo off
setlocal
set "ROOT=%~1"
if not defined ROOT set /p "ROOT=Paste the portable folder path (with Veyra.exe): "
if not exist "%ROOT%\GameSub\runtime\python.exe" (
  echo Select a compatible LocalizationPlus portable folder.
  if "%~1"=="" pause
  exit /b 1
)
"%ROOT%\GameSub\runtime\python.exe" -I -B "%~dp0apply_portable_delta.py" "%ROOT%" {mode}
set "RESULT=%ERRORLEVEL%"
if "%~1"=="" pause
exit /b %RESULT%
"""


def file_hashes(archive, names):
    members = set(archive.namelist())
    result = {}
    for name in names:
        if name not in members:
            result[name] = None
            continue
        with archive.open(name) as stream:
            result[name] = hashlib.file_digest(stream, "sha256").hexdigest()
    return result


def package(bases, staging, output, label, source, *, version="2.2.4", test_only=False):
    if not re.fullmatch(r"[a-zA-Z0-9_-]+", label):
        raise ValueError("Invalid update ID.")
    if version not in ("2.2.2", "2.2.4", "2.2.5"):
        raise ValueError("Unsupported portable host version.")
    identity = LEGACY_IDENTITY if version == "2.2.2" else IDENTITY
    player = identity[-1]
    app = player.rsplit("/", 1)[0]
    all_files = sorted(p.relative_to(staging).as_posix() for p in staging.rglob("*") if p.is_file())
    if (player not in all_files or any(not allowed(name) or not name.startswith((app + "/", "GameSub/"))
                                       for name in all_files)
            or len(set(map(str.lower, all_files))) != len(all_files)):
        raise ValueError("Supply the new player and only eligible update files.")
    # The package must include a newly built x64 Windows player, not a donor EXE.
    with safe_path(staging, player).open("rb") as native:
        head = native.read(64)
        if not test_only:
            if len(head) < 64 or head[:2] != b"MZ":
                raise ValueError("The staged player is not a Windows EXE.")
            native.seek(int.from_bytes(head[60:64], "little"))
            if native.read(6) != b"PE\0\0\x64\x86":
                raise ValueError("The staged player is not Windows x64.")

    target = {path: digest(safe_path(staging, path)) for path in all_files}
    text = {path: safe_path(staging, path).read_bytes().replace(b"\r\n", b"\n")
            for path in all_files if Path(path).suffix in {".py", ".qml", ".js", ".md", ".html"}}
    rows = []
    needed = set()
    for base in bases:
        with ZipFile(base) as archive:
            meta = json.loads(archive.read(f"{app}/package-manifest.json"))
            gpu = meta["gpuPackage"]
            if (meta["version"] != version or gpu not in ("NVIDIA", "AMD")
                    or archive.read("portable-package.txt") != f"VEYRA_PORTABLE_V1\n{gpu}\n".encode()
                    or archive.read("current-version.txt") != f"{version}\n\n".encode()
                    or archive.getinfo("GameSub/runtime/python.exe").file_size == 0):
                raise ValueError(f"Unsupported base: {base.name}")
            before = file_hashes(archive, all_files)
            anchors = file_hashes(archive, identity)
            if None in anchors.values() or anchors[player] == target[player]:
                raise ValueError(f"{base.name} is missing its base player or uses the staged player already.")
            for path, previous in before.items():
                if previous == target[path]:
                    continue
                if previous is not None and path in text and archive.read(path).replace(b"\r\n", b"\n") == text[path]:
                    continue
                needed.add(path)
            rows.append(dict(archive=base.name, gpu=gpu, identity=anchors, before=before))
    if len({row["gpu"] for row in rows}) != len(rows):
        raise ValueError("Supply at most one exact base per GPU edition.")
    changed = {name: value for name, value in target.items() if name in needed}
    for row in rows:
        row["before"] = {name: row["before"][name] for name in changed}
    manifest = dict(schema=SCHEMA, id=label, source=source, testOnly=test_only, files=changed, bases=rows)
    instructions = (
        f"# LocalizationPlus {version} 便携增量更新\n\n"
        "适用旧包：\n" + "".join(f"- {row['archive']}\n" for row in rows) +
        "\n1. 完全退出 Veyra，解压本更新包。\n"
        "2. 双击 Apply.cmd，输入原来 Veyra.exe 所在文件夹的完整路径（不带引号）；"
        "看到验证完成后，照常启动原来的 Veyra.exe。\n"
        "3. 要恢复旧版，退出 Veyra，在同一更新包运行 Rollback.cmd，并输入同一个路径。\n\n"
        "更新前会校验旧程序与要替换的文件，并把原文件备份到原目录的 .localizationplus-update。"
        "不会覆盖字幕库、用户设置或 hud-layout.json。适用版本以校验结果为准。"
        "如果播放器已经下载了等待重启的 GameSub 组件更新，请先完成该更新，再确认当前版本是否适用。\n"
    )
    if test_only:
        instructions = "# 仅测试更新机制，包含模拟播放器，请勿用于真实安装。\n\n" + instructions
    with ZipFile(output, "x", ZIP_DEFLATED, compresslevel=6) as archive:
        archive.write(INSTALLER, INSTALLER.name)
        archive.writestr("Apply.cmd", LAUNCHER.format(mode="").replace("\n", "\r\n"))
        archive.writestr("Rollback.cmd", LAUNCHER.format(mode="--rollback").replace("\n", "\r\n"))
        archive.writestr("README.md", instructions)
        archive.writestr("delta-manifest.json", json.dumps(manifest, indent=2) + "\n")
        for name in changed:
            archive.write(safe_path(staging, name), f"payload/{name}")
    with ZipFile(output) as archive:
        if file_hashes(archive, [f"payload/{name}" for name in changed]) != {
                f"payload/{name}": value for name, value in changed.items()}:
            raise ValueError(f"The generated ZIP failed verification: {output}")
    return manifest


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", type=Path, action="append", required=True)
    parser.add_argument("--staging", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--id", required=True)
    parser.add_argument("--source-tree", required=True)
    parser.add_argument("--version", choices=("2.2.2", "2.2.4", "2.2.5"), default="2.2.4")
    args = parser.parse_args()
    result = package(args.base, args.staging, args.output, args.id, args.source_tree, version=args.version)
    print(f"{args.output}: {len(result['files'])} changed files, {args.output.stat().st_size:,} bytes")
