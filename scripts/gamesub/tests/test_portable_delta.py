# SPDX-License-Identifier: GPL-3.0-only
import io
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
from unittest import TestCase
from unittest.mock import patch
from zipfile import ZipFile

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import apply_portable_delta as installer
import package_portable_delta as generator


class PortableDeltaTest(TestCase):
    def setUp(self):
        scratch = TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        root = Path(scratch.name).resolve()
        stage = root / "stage"
        self.originals = {
            "Veyra.exe": b"launcher",
            "portable-package.txt": b"VEYRA_PORTABLE_V1\nNVIDIA\n",
            "current-version.txt": b"2.2.4\n\n",
            "app/veyra_qml_ui.exe": b"previous player",
            "app/qml/Veyra/Main.qml": b"old main",
            "app/qml/Veyra/SettingsPage.qml": b"unchanged settings\r\n",
            "app/package-manifest.json": b'{"gpuPackage":"NVIDIA","version":"2.2.4"}',
            "GameSub/runtime/python.exe": b"existing python",
            "GameSub/ui/hud-layout.json": b"user layout",
            "GameSub/music/local.sqlite": b"user database",
            "runtime_local/user-data-2.0.0/qml-preferences.v1.json": b"user preferences",
        }
        self.after = {
            "app/veyra_qml_ui.exe": b"candidate player",
            "app/qml/Veyra/Main.qml": b"new main",
            "app/qml/Veyra/SettingsPage.qml": b"unchanged settings\n",
            "GameSub/ui/hud-layout-editor.html": b"new editor",
        }
        self.install = root / "install"
        self.update = root / "update"
        base = root / "base.zip"
        with ZipFile(base, "x") as z:
            for name, contents in self.originals.items():
                z.writestr(name, contents)
            z.extractall(self.install)
        for name, contents in self.after.items():
            dest = stage / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(contents)
        archive = root / "test-only.zip"
        generator.package([base], stage, archive, "test", "fixture", test_only=True)
        with ZipFile(archive) as z:
            z.extractall(self.update)

    def assert_original(self):
        self.assertFalse((self.install / "GameSub/ui/hud-layout-editor.html").exists())
        for name, contents in self.originals.items():
            self.assertEqual((self.install / name).read_bytes(), contents, name)

    @patch("apply_portable_delta.require_closed")
    def test_225_exact_base_applies_and_rolls_back(self, _):
        self.originals['current-version.txt'] = b'2.2.5\n\n'
        self.originals['app/package-manifest.json'] = b'{"gpuPackage":"NVIDIA","version":"2.2.5"}'
        for name in ('current-version.txt', 'app/package-manifest.json'):
            (self.install / name).write_bytes(self.originals[name])
        root = self.install.parent
        with ZipFile(root / 'base225.zip', 'x') as z:
            for name, body in self.originals.items():
                z.writestr(name, body)
        generator.package([root / 'base225.zip'], root / 'stage', root / '225.zip',
                          'test225', 'fixture', version='2.2.5', test_only=True)
        update = root / 'update225'
        with ZipFile(root / '225.zip') as z:
            z.extractall(update)
        with patch('sys.stdout', new_callable=io.StringIO):
            installer.run(update, self.install)
            self.assertEqual((self.install / 'app/veyra_qml_ui.exe').read_bytes(), b'candidate player')
            self.assertEqual((self.install / 'current-version.txt').read_bytes(), b'2.2.5\n\n')
            installer.run(update, self.install, rollback=True)
        self.assert_original()

    @patch("apply_portable_delta.require_closed")
    def test_only_changed_files_apply_and_restore(self, _):
        manifest = json.loads((self.update / "delta-manifest.json").read_bytes())
        self.assertEqual(set(manifest["files"]), {
            "app/veyra_qml_ui.exe", "app/qml/Veyra/Main.qml", "GameSub/ui/hud-layout-editor.html"})
        with patch("sys.stdout", new_callable=io.StringIO):
            installer.run(self.update, self.install)
            for name, contents in self.after.items():
                self.assertEqual((self.install / name).read_bytes().replace(b"\r\n", b"\n"), contents)
            self.assertEqual((self.install / "GameSub/ui/hud-layout.json").read_bytes(), b"user layout")
            installer.run(self.update, self.install, rollback=True)
        self.assert_original()

    @patch("apply_portable_delta.require_closed")
    def test_existing_modified_file_blocks_every_write(self, _):
        main = self.install / "app/qml/Veyra/Main.qml"
        main.write_bytes(b"local customization")
        with self.assertRaisesRegex(ValueError, "Unexpected file version"):
            installer.run(self.update, self.install)
        self.assertEqual(main.read_bytes(), b"local customization")
        self.assertEqual((self.install / "app/veyra_qml_ui.exe").read_bytes(), b"previous player")
        self.assertFalse((self.install / ".localizationplus-update").exists())

    @patch("apply_portable_delta.require_closed")
    def test_refuses_to_compete_with_pending_component_update(self, _):
        pending = self.install / "GameSub/.updates/pending.json"
        pending.parent.mkdir()
        pending.write_text("{}")
        with self.assertRaisesRegex(ValueError, "component update is pending"):
            installer.run(self.update, self.install)
        self.assertTrue(pending.is_file())
        self.assert_original()

    @patch("apply_portable_delta.require_closed")
    def test_replacement_failure_restores_previous_writes(self, _):
        write = installer.replace

        def locked(source, dest, expected):
            if source == self.update / "payload/app/veyra_qml_ui.exe":
                raise PermissionError("player locked")
            write(source, dest, expected)

        with patch.object(installer, "replace", locked), self.assertRaises(PermissionError):
            installer.run(self.update, self.install)
        self.assert_original()

    def include_radio(self):
        paths = sorted(installer.RADIO_FILES)
        manifest_path = self.update / "delta-manifest.json"
        manifest = json.loads(manifest_path.read_bytes())
        original, = manifest["bases"]
        manifest["bases"] = [
            {**original, "before": {**original["before"], **{path: None for path in paths}}},
            {**original, "before": {**original["before"], **{
                path: installer.hashlib.sha256(("old " + path).encode()).hexdigest() for path in paths}}},
        ]
        config = json.dumps({"version": 1, "resources": [{
            "id": "radio", "backend": "compact", "database": "radio/tracks.sqlite",
            "config": "radio/engine.json", "index": "radio/postings.index.json", "subtitles": {
                lang: f"radio/subtitles.{lang}.sqlite" for lang in ("zh-Hans", "zh-Hant")
            }
        }]})
        for name, value in {**{path: "new " + path for path in paths},
                            installer.RESOURCE_MANIFEST: config}.items():
            payload = self.update / "payload" / name
            payload.parent.mkdir(parents=True, exist_ok=True)
            payload.write_text(value, encoding="utf-8")
            manifest["files"][name] = installer.digest(payload)
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        return paths, config

    @patch("apply_portable_delta.require_closed")
    def test_selects_installed_radio_version_and_restores_it_without_touching_resource_config(self, _):
        paths, config = self.include_radio()
        config_path = self.install / installer.RESOURCE_MANIFEST
        config_path.write_text(config + "\n", encoding="utf-8")
        for name in paths:
            path = self.install / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("old " + name, encoding="utf-8")
        installer.run(self.update, self.install)
        self.assertTrue(all((self.install / name).read_text("utf-8") == "new " + name for name in paths))
        installer.run(self.update, self.install, rollback=True)
        self.assertTrue(all((self.install / name).read_text("utf-8") == "old " + name for name in paths))
        self.assertEqual(config_path.read_text("utf-8"), config + "\n")
        self.assert_original()

    @patch("apply_portable_delta.require_closed")
    def test_provisions_missing_radio_and_resource_config_then_rolls_back(self, _):
        paths, config = self.include_radio()
        config_path = self.install / installer.RESOURCE_MANIFEST
        installer.run(self.update, self.install)
        self.assertTrue(all((self.install / name).is_file() for name in paths))
        self.assertEqual(config_path.read_text("utf-8"), config)
        installer.run(self.update, self.install, rollback=True)
        self.assertTrue(all(not (self.install / name).exists() for name in paths))
        self.assertFalse(config_path.exists())
        self.assert_original()

    @patch("apply_portable_delta.require_closed")
    def test_unrelated_resource_layout_prevents_any_write(self, _):
        paths, config = self.include_radio()
        path = self.install / installer.RESOURCE_MANIFEST
        path.write_text(config.replace("radio/tracks.sqlite", "local/other.sqlite"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "different radio layout"):
            installer.run(self.update, self.install)
        self.assertTrue(all(not (self.install / name).exists() for name in paths))
        self.assertFalse((self.install / ".localizationplus-update").exists())
        self.assert_original()
