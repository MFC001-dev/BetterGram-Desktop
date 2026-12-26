import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location(
    "badge_admin", ROOT / "badge_admin.py")
badge_admin = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(badge_admin)


class BadgeAdminTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # 1024-bit key keeps the test fast; format is size-agnostic.
        cls.key = badge_admin.gen_key(bits=1024)
        cls.n = int(cls.key["n"], 16)

    def test_sign_verify_roundtrip(self):
        entry = badge_admin.sign_entry(123456789, "supporter", 1893456000, self.key)
        self.assertTrue(badge_admin.verify_entry(entry, self.n))

    def test_verified_level_roundtrip(self):
        entry = badge_admin.sign_entry(123456789, "verified", 0, self.key)
        self.assertTrue(badge_admin.verify_entry(entry, self.n))

    def test_multiple_levels_per_uid(self):
        with tempfile.TemporaryDirectory() as tmp:
            key_path = str(Path(tmp) / "key.json")
            reg_path = str(Path(tmp) / "badges.json")
            Path(key_path).write_text(json.dumps(self.key), "utf-8")
            for level in ("admin", "verified"):
                rc = badge_admin.main([
                    "issue", "--key", key_path, "--file", reg_path,
                    "--uid", "42", "--level", level, "--days", "0"])
                self.assertEqual(rc, 0)
            # Re-issuing the same level replaces only that entry.
            rc = badge_admin.main([
                "issue", "--key", key_path, "--file", reg_path,
                "--uid", "42", "--level", "admin", "--days", "30"])
            self.assertEqual(rc, 0)
            badges = badge_admin.load_registry(reg_path)["badges"]
            self.assertEqual(len(badges), 2)
            for entry in badges:
                self.assertTrue(badge_admin.verify_entry(entry, self.n))
            # Revoking one level keeps the other.
            rc = badge_admin.main([
                "revoke", "--file", reg_path, "--uid", "42",
                "--level", "verified"])
            self.assertEqual(rc, 0)
            badges = badge_admin.load_registry(reg_path)["badges"]
            self.assertEqual([b["level"] for b in badges], ["admin"])

    def test_tampered_level_rejected(self):
        entry = badge_admin.sign_entry(123456789, "supporter", 1893456000, self.key)
        entry["level"] = "admin"
        self.assertFalse(badge_admin.verify_entry(entry, self.n))

    def test_tampered_uid_and_exp_rejected(self):
        entry = badge_admin.sign_entry(123456789, "admin", 1893456000, self.key)
        by_uid = dict(entry, uid=987654321)
        self.assertFalse(badge_admin.verify_entry(by_uid, self.n))
        by_exp = dict(entry, exp=1893456001)
        self.assertFalse(badge_admin.verify_entry(by_exp, self.n))

    def test_issue_revoke_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            key_path = str(Path(tmp) / "key.json")
            reg_path = str(Path(tmp) / "badges.json")
            Path(key_path).write_text(json.dumps(self.key), "utf-8")
            rc = badge_admin.main([
                "issue", "--key", key_path, "--file", reg_path,
                "--uid", "42", "--level", "admin", "--days", "0"])
            self.assertEqual(rc, 0)
            registry = badge_admin.load_registry(reg_path)
            self.assertEqual(len(registry["badges"]), 1)
            entry = registry["badges"][0]
            self.assertEqual(entry["exp"], 0)
            self.assertTrue(badge_admin.verify_entry(entry, self.n))
            rc = badge_admin.main(["revoke", "--file", reg_path, "--uid", "42"])
            self.assertEqual(rc, 0)
            self.assertEqual(badge_admin.load_registry(reg_path)["badges"], [])


if __name__ == "__main__":
    unittest.main()
