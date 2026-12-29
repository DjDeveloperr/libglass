#!/usr/bin/env python3
"""Run without KDE. Tests never read or reconfigure the desktop."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

BASE = Path(__file__).resolve().parents[1]
ALL = ("apply", "--with-decoration", "--with-theme", "--with-rules")
RULE = "libglass-csd-apps-v2"


class ConfigTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.env = dict(PATH=os.environ["PATH"], HOME=tmp.name, XDG_CONFIG_HOME=str(self.root))
        self.kw = self.root / "kwinrc"
        self.rules = self.root / "kwinrulesrc"
        self.plasma = self.root / "plasmarc"
        self.kw.write_bytes(b"# custom\r\n[Plugins]\r\nblurEnabled=false\r\n[org.kde.kdecoration2]\r\n"
                            b"library=custom\r\nButtonsOnRight=AX\r\nButtonsOnLeft=I\r\n"
                            b"[Tiling][DP-1]\r\nfoo=bar")
        self.plasma.write_text("[Theme]\nname=orchid\n[Other]\nEnabled=true\n")
        self.rules.write_text("[General]\nOrder=abc,123\n[abc]\nwmclass=mail\n[123]\nwmclass=editor\n")
        (self.root / "kdeglobals").write_text("[Icons]\nTheme=foo\n")

    def cli(self, *args, fail=False, script="libglass-kde-apply"):
        p = subprocess.run([BASE / script, *args], env=self.env, text=True, capture_output=True)
        self.assertEqual(p.returncode != 0, fail, p.stderr)

    def files(self):
        return {p.name: p.read_bytes() for p in self.root.iterdir() if p.is_file()}

    def test_default_and_full_restore(self):
        original = self.files()
        self.cli()
        self.cli("revert")
        self.assertEqual(original, self.files())
        self.cli("apply")
        self.assertIn("libglassEnabled=true", self.kw.read_text())
        self.assertIn("blurEnabled=false", self.kw.read_text())
        for name in ("kwinrulesrc", "plasmarc", "kdeglobals"):
            self.assertEqual(original[name], self.files()[name])
        self.cli("--revert", script="install.sh")
        self.assertEqual(original, self.files())
        self.cli(*ALL)
        self.cli(*ALL)
        self.cli("apply", fail=True)
        self.assertIn(f"Order=abc,123,{RULE}\n", self.rules.read_text())
        self.assertIn("ButtonsOnLeft=XIA", self.kw.read_text())
        self.assertIn("blurEnabled=false", self.kw.read_text())
        self.assertIn("name=libglass-aurora", self.plasma.read_text())
        self.cli("revert")
        self.assertEqual(original, self.files())

    def test_legacy_and_migration(self):
        for order in ("count=2", "count=2\nrules=1,2"):
            self.rules.write_text(f"[General]\n{order}\n[1]\nwmclass=a\n[2]\nwmclass=b\n")
            original = self.files()
            self.cli(*ALL)
            self.assertIn("count=3", self.rules.read_text())
            self.assertIn(f"rules=1,2,{RULE}", self.rules.read_text())
            self.cli("revert")
            self.assertEqual(original, self.files())
        self.cli(*ALL)
        migrated = self.rules.read_text().replace("count=3\nrules=", "Order=").replace(
            "rules=1,2," + RULE + "\ncount=3", "Order=1,2," + RULE)
        self.rules.write_text(migrated.replace("Order=1,2,", "Order=3,1,2,") + "\n[3]\nwmclass=extra\n")
        self.kw.write_text(self.kw.read_text() + "\n[Later]\nother=1\n")
        self.cli("revert")
        self.assertIn("Order=3,1,2\n", self.rules.read_text())
        self.assertNotIn(RULE, self.rules.read_text())
        self.assertIn("other=1", self.kw.read_text())
        self.assertIn("library=custom", self.kw.read_text())

    def test_recover_legacy(self):
        self.kw.write_text("[Plugins]\nlibglassEnabled=true\nblurEnabled=false\n"
                           "[org.kde.kdecoration2]\nlibrary=org.kde.libglass\nButtonsOnLeft=XIA\n")
        self.rules.write_text("[General]\nOrder=abc\ncount=1\nrules=libglass-csd-apps\n"
                              "[abc]\nwmclass=keep\n[libglass-csd-apps]\n"
                              "Description=Liquid Glass CSD Apps (No Duplicate Titlebar)\n")
        self.plasma.write_text("[Theme]\nname=libglass-aurora\n")
        self.cli("recover-legacy")
        self.assertEqual(self.rules.read_text(), "[General]\nOrder=abc\n[abc]\nwmclass=keep\n")
        self.assertNotIn("org.kde.libglass", self.kw.read_text())
        self.assertNotIn("blurEnabled", self.kw.read_text())
        self.assertNotIn("libglass-aurora", self.plasma.read_text())
        self.assertTrue((self.root / "libglass-kde/before-legacy-recovery.json").exists())

    def test_empty_and_invalid(self):
        for path in (self.kw, self.rules, self.plasma):
            path.unlink()
        original = self.files()
        self.cli(*ALL)
        self.cli("revert")
        self.assertEqual(original, self.files())
        for rules in ("[General]\ncount=3\n", "[General]\nOrder=missing\n", f"[{RULE}]\nx=y\n"):
            self.rules.write_text(rules)
            original = self.files()
            self.cli(*ALL, fail=True)
            self.assertEqual(original, self.files())
        self.kw.symlink_to(self.rules)
        original = self.files()
        self.cli("apply", fail=True)
        self.assertEqual(original, self.files())


if __name__ == "__main__":
    unittest.main()
