import importlib.util
import io
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CHECKER = ROOT / "tools/ci/arch-check.py"
SPEC = importlib.util.spec_from_file_location("arch_check", CHECKER)
arch = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(arch)


class ArchitectureCheckTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def copy(self, *paths):
        for path in paths:
            target = self.root / path
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / path, target)

    def copy_frontend(self):
        shutil.copytree(ROOT / arch.STATIC, self.root / arch.STATIC)
        self.copy(arch.WEB)

    def append(self, path, text):
        with (self.root / path).open("a", encoding="utf-8") as handle:
            handle.write(f"\n{text}\n")

    def assert_rule_fails(self, check, expected, *args):
        output = io.StringIO()
        with redirect_stdout(output):
            self.assertTrue(arch.report("test rule", check, self.root, *args))
        result = output.getvalue()
        self.assertIn("FAIL test rule", result)
        self.assertRegex(result, expected)

    def test_real_repo_passes(self):
        result = subprocess.run(
            [sys.executable, str(CHECKER), "--root", str(ROOT)],
            capture_output=True, encoding="utf-8",
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_catches_missing_systemd_hardening(self):
        unit = "debian/microduck-cam.service"
        self.copy(unit, "debian/microduck-cam.install", "daemons/cam/CMakeLists.txt",
                  "daemons/control/50-microduck-control.preset")
        path = self.root / unit
        source = path.read_text(encoding="utf-8")
        path.write_text(source.replace("NoNewPrivileges=yes\n", ""), encoding="utf-8")
        self.assert_rule_fails(arch.check_systemd, rf"{re.escape(unit)}:.*NoNewPrivileges=yes")

    def test_catches_duplicate_html_id(self):
        self.copy_frontend()
        index = arch.STATIC / "index.html"
        duplicate = sorted(arch.page(self.root).ids)[0]
        self.append(index, f'<div id="{duplicate}"></div>')
        self.assert_rule_fails(arch.check_frontend, rf"index\.html:\d+: duplicate HTML id {re.escape(repr(duplicate))}")

    def test_catches_dangling_js_dom_id(self):
        self.copy_frontend()
        self.append(arch.SCRIPTS[0], '$("non-existent-widget-id");')
        self.assert_rule_fails(arch.check_frontend, r"view\.js:\d+: missing DOM id 'non-existent-widget-id'")

    def test_matches_dynamic_ids_and_checks_template_expressions(self):
        self.copy_frontend()
        self.append(arch.SCRIPTS[1], """
const widget = document.createElement("div");
widget.id = 'assigned-id';
const markup = "<div id=\\"template-id\\" data-id=\\"unrelated-id\\"></div>";
document.getElementById('assigned-id');
document.getElementById("template-id");
""")
        self.assertEqual(arch.check_frontend(self.root), [])
        self.append(arch.SCRIPTS[1], '''const label = \x60${document.getElementById('unrelated-id')}\x60;''')
        self.assert_rule_fails(arch.check_frontend, r"scene\.js:\d+: missing DOM id 'unrelated-id'")

    def test_catches_js_syntax_error(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("node unavailable")
        self.copy_frontend()
        self.append(arch.SCRIPTS[0], "const = ;")
        self.assert_rule_fails(arch.check_js_syntax, r"view\.js:.*\n[\s\S]*SyntaxError", node)

    def test_catches_inline_js_syntax_error(self):
        node = shutil.which("node")
        if node is None:
            self.skipTest("node unavailable")
        self.copy_frontend()
        self.append(arch.STATIC / "index.html", "<script>const = ;</script>")
        self.assert_rule_fails(arch.check_js_syntax, r"index\.html:.*\n[\s\S]*SyntaxError", node)

    def test_catches_unknown_api_route(self):
        self.copy_frontend()
        self.append(arch.WEB, '// if (path == "/api/unknown/foo") return;')
        self.append(arch.SCRIPTS[0], 'fetch("/api/unknown/foo");')
        self.assert_rule_fails(arch.check_frontend, r"view\.js:\d+: unregistered API route /api/unknown/foo")

    def test_catches_unknown_api_route_in_scene_js(self):
        self.copy_frontend()
        self.append(arch.SCRIPTS[1], 'fetch("/api/unknown/scene");')
        self.assert_rule_fails(arch.check_frontend, r"scene\.js:\d+: unregistered API route /api/unknown/scene")

    def test_catches_orphan_completion(self):
        self.copy("CMakeLists.txt", arch.INSTALL_TEST)
        for path in (ROOT / "daemons").glob("*/CMakeLists.txt"):
            self.copy(path.relative_to(ROOT))
        for path in (ROOT / "libs").glob("*/CMakeLists.txt"):
            self.copy(path.relative_to(ROOT))
        shutil.copytree(ROOT / arch.COMPLETIONS, self.root / arch.COMPLETIONS)
        (self.root / arch.COMPLETIONS / "ghostctl").write_text("# bash completion\n", encoding="utf-8")
        self.assert_rule_fails(arch.check_completions, r"tools/completions/ghostctl: no CLI registered")

    def test_catches_missing_daemon_module_registration(self):
        self.copy("CMakeLists.txt", arch.SELFTEST, arch.INSTALL_TEST)
        for path in (ROOT / "debian").glob("microduck-*.service"):
            self.copy(path.relative_to(ROOT))
        selftest = self.root / arch.SELFTEST
        selftest.write_text(selftest.read_text(encoding="utf-8").replace('"view"', '"other"'), encoding="utf-8")
        self.assert_rule_fails(arch.check_modules, r"tools/board/selftest\.py: missing module view")

    def test_catches_missing_selftest_socket(self):
        self.copy(arch.PATHS, arch.SELFTEST)
        self.append(arch.PATHS, 'inline constexpr char FAKE_SOCK[] = "/run/microduck/fake/state.sock";')
        self.assert_rule_fails(arch.check_sockets, r"tools/board/selftest\.py: missing @FAKE_SOCK@")

    def test_catches_missing_governance_docs(self):
        self.assert_rule_fails(arch.check_governance, r"AGENTS\.md: missing repository agent governance document")
        self.copy("AGENTS.md")
        self.assert_rule_fails(arch.check_governance, r"\.github/pull_request_template\.md: missing PR governance checklist")


if __name__ == "__main__":
    unittest.main()
