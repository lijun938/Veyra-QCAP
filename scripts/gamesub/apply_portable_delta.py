# SPDX-License-Identifier: GPL-3.0-only
"""Apply or roll back a LocalizationPlus portable file update."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile

SCHEMA = "veyra.localizationplus.portable-delta.v1"
IDENTITY = ("portable-package.txt", "current-version.txt", "app/veyra_qml_ui.exe")
LEGACY_IDENTITY = (*IDENTITY[:2], "versions/2.2.2/veyra_qml_ui.exe")
RESOURCE_MANIFEST = "GameSub/resources.json"
RADIO_FILES = frozenset("GameSub/radio/" + name for name in (
    "engine.json", "tracks.sqlite", "subtitles.zh-Hans.sqlite", "subtitles.zh-Hant.sqlite",
    "postings.index.json", "postings.counts.npy", "postings.offsets.npy", "postings.packed.npy",
))


def allowed(path):
    if not all(re.fullmatch(r"[a-zA-Z0-9_-]+(?:\.[a-zA-Z0-9_-]+)*", part)
               for part in path.split("/")):
        return False
    if path.startswith("versions/2.2.2/"):
        path = "app/" + path.removeprefix("versions/2.2.2/")
    return (path in {"app/veyra_qml_ui.exe", "app/qml/Veyra/Main.qml", "app/qml/Veyra/SettingsPage.qml",
                     "app/qml/Veyra/DialogHost.qml", "app/qml/Veyra/NpcSubtitleModeRow.qml"}
            or path == RESOURCE_MANIFEST or path in RADIO_FILES
            or re.fullmatch(r"app/shaders/(?:[A-Za-z0-9_-]+/)*[A-Za-z0-9_.-]+\.dxil", path) is not None
            or re.fullmatch(r"GameSub/ui/(?:[A-Za-z]+\.qml|hud-layout-editor\.html|README\.md|"
                            r"hud-preview/(?:[A-Za-z0-9-]+\.png|bounds\.js))", path) is not None
            or re.fullmatch(r"GameSub/app/gamesub/(?:police_[a-z_]+|broadcast_stream|config|multi|veyra_worker|web)\.py", path)
                is not None)


def safe_path(root, name):
    here = root
    for part in name.split("/"):
        here = here / part
        try:
            attrs = here.lstat()
        except FileNotFoundError:
            continue
        if (stat.S_ISLNK(attrs.st_mode)
                or getattr(attrs, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT):
            raise ValueError(f"Unexpected link or junction: {here}")
    return here


def digest(path):
    try:
        with path.open("rb") as stream:
            return hashlib.file_digest(stream, "sha256").hexdigest()
    except FileNotFoundError:
        return None


def replace(source, target, expected):
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=target.parent, prefix=".veyra-delta-", delete=False) as scratch:
        tmp = Path(scratch.name)
    try:
        shutil.copyfile(source, tmp)
        if digest(tmp) != expected:
            raise ValueError(f"Copy failed verification: {target}")
        os.replace(tmp, target)
    finally:
        tmp.unlink(missing_ok=True)


def verify(root, entries):
    for name, expected in entries.items():
        if digest(safe_path(root, name)) != expected:
            raise ValueError(f"Unexpected file version: {name}")


def restore(root, backup, before, after):
    verify(backup, before)
    for name, expected in before.items():
        if digest(safe_path(root, name)) not in (expected, after[name]):
            raise ValueError(f"File was modified after the update: {name}")
    for name, expected in before.items():
        target = safe_path(root, name)
        if digest(target) == expected:
            continue
        if expected is None:
            target.unlink()
        else:
            replace(safe_path(backup, name), target, expected)
    verify(root, before)


def require_closed():
    if os.name == "nt":
        output = subprocess.check_output(["tasklist.exe", "/FO", "CSV", "/NH"], timeout=15)
        if re.search(rb'"(?:Veyra|veyra_qml_ui|veyra_update_worker)\.exe"', output, re.I):
            raise ValueError("Close all Veyra windows and wait for its update worker to exit.")


def check_radio_paths(path):
    """Keep existing resource settings; update only the radio files they actually use."""
    try:
        doc = json.loads(path.read_text(encoding="utf-8"))
        if doc["version"] != 1 or not isinstance(doc["resources"], list):
            raise ValueError
        rows = doc["resources"]
        radio, = [r for r in rows if r["id"] == "radio"]
        if (radio["backend"] != "compact"
                or radio["database"] != "radio/tracks.sqlite"
                or radio["config"] != "radio/engine.json"
                or radio["index"] != "radio/postings.index.json"
                or any(radio["subtitles"][lang] != f"radio/subtitles.{lang}.sqlite"
                       for lang in ("zh-Hans", "zh-Hant"))):
            raise ValueError
    except (TypeError, KeyError, ValueError) as exc:
        raise ValueError("The existing GameSub/resources.json uses a different radio layout; it was left untouched.") from exc


def run(package, install, rollback=False):
    root = install.resolve(strict=True)
    package = package.resolve(strict=True)
    if not (root / "Veyra.exe").is_file():
        raise ValueError("Select the existing portable folder containing Veyra.exe.")
    require_closed()
    if any(safe_path(root, f"GameSub/.updates/{name}").exists()
           for name in ("pending.json", "transaction.json")):
        raise ValueError("A GameSub component update is pending. Finish it and verify the base version first.")
    manifest_file = package / "delta-manifest.json"
    raw = manifest_file.read_bytes()
    manifest = json.loads(raw)
    label = manifest["id"]
    files = manifest["files"]
    if (manifest["schema"] != SCHEMA or not re.fullmatch(r"[a-zA-Z0-9_-]+", label)
            or not files or len({name.lower() for name in files}) != len(files)
            or not all(allowed(name) for name in files)):
        raise ValueError("Invalid update manifest.")

    radio = bool(RADIO_FILES.intersection(files))
    if (radio and not RADIO_FILES.issubset(files)) or (RESOURCE_MANIFEST in files) != radio:
        raise ValueError("The radio update must supply the complete bundle and a default resource manifest.")
    default_manifest = files.pop(RESOURCE_MANIFEST) if radio else None
    backup = safe_path(root, f".localizationplus-update/{label}")
    state_path = safe_path(backup, "selected-base.json")
    if not rollback and backup.exists():
        raise ValueError("An update backup already exists; use Rollback first.")

    checked = {}

    def installed_hash(name):
        if name not in checked:
            checked[name] = digest(safe_path(root, name))
        return checked[name]

    def matches(base):
        return (set(base["identity"]) in (set(IDENTITY), set(LEGACY_IDENTITY)) and all(
            installed_hash(n) == h
            for n, h in base["identity"].items()
            if not rollback or n not in files))

    if rollback:
        if (backup / "delta-manifest.json").read_bytes() != raw:
            raise ValueError("Rollback requires the original update package.")
    candidates = [(i, base) for i, base in enumerate(manifest["bases"]) if matches(base)]
    add_manifest = False
    if rollback and state_path.is_file():
        state = json.loads(state_path.read_bytes())
        candidates = [row for row in candidates if row[0] == state["index"]]
        add_manifest = radio and state.get("addedResourceManifest") is True
    elif not rollback and len(candidates) > 1:
        candidates = [row for row in candidates if set(row[1]["before"]) == set(files) and all(
            installed_hash(n) == h for n, h in row[1]["before"].items())]
    if len(candidates) != 1 or set(candidates[0][1]["before"]) != set(files):
        raise ValueError("This update does not match the installed player or radio files.")
    index, base = candidates[0]
    before = dict(base["before"])
    payload = package / "payload"
    if radio and not rollback:
        resource_path = safe_path(root, RESOURCE_MANIFEST)
        add_manifest = not resource_path.exists()
        check_radio_paths(safe_path(payload, RESOURCE_MANIFEST) if add_manifest else resource_path)
    if add_manifest:
        before[RESOURCE_MANIFEST] = None
        files[RESOURCE_MANIFEST] = default_manifest
    if rollback:
        restore(root, backup, before, files)
        shutil.rmtree(backup)
        print("Rollback verified. Start Veyra.exe as usual.")
        return
    verify(root, before)
    verify(payload, files)
    changed = {n: h for n, h in files.items() if h != before[n]}
    if not changed:
        print("Already up to date. Start Veyra.exe as usual.")
        return
    backup.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=backup.parent, prefix="preflight-") as scratch:
        staged = Path(scratch) / "backup"
        staged.mkdir()
        for name, expected in before.items():
            if expected is not None:
                replace(safe_path(root, name), safe_path(staged, name), expected)
        (staged / "delta-manifest.json").write_bytes(raw)
        (staged / "selected-base.json").write_text(json.dumps(
            dict(index=index, addedResourceManifest=add_manifest)), encoding="utf-8")
        staged.rename(backup)
    try:
        for name, expected in changed.items():
            replace(safe_path(payload, name), safe_path(root, name), expected)
        verify(root, files)
    except Exception:
        restore(root, backup, before, files)
        shutil.rmtree(backup)
        raise
    print(f"Updated and verified {len(changed)} files. Start Veyra.exe as usual.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("install", type=Path)
    parser.add_argument("--rollback", action="store_true")
    args = parser.parse_args()
    try:
        run(Path(__file__).resolve().parent, args.install, args.rollback)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        parser.exit(1, f"{error}\n")
