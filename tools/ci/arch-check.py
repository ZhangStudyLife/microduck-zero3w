#!/usr/bin/env python3
"""Check repository contracts without building or accessing the board."""

import argparse
import ast
import os
import re
import shutil
import subprocess
import tempfile
from fnmatch import fnmatchcase
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import unquote, urlsplit

ROOT = Path(__file__).resolve().parents[2]
PATHS = Path("libs/ipc/include/microduck/ipc/paths.hpp")
SELFTEST = Path("tools/board/selftest.py")
INSTALL_TEST = Path("tools/ci/install-test.sh")
COMPLETIONS = Path("tools/completions")
STATIC = Path("daemons/view/static")
WEB = Path("daemons/view/src/web.cpp")
SCRIPTS = (STATIC / "view.js", STATIC / "scene.js")

SOURCE_TOKEN = re.compile(
    r"(?P<comment>//[^\n]*|/\*[\s\S]*?\*/)|"
    r'''(?P<string>"(?:\\[\s\S]|[^"\\\n])*"|'(?:\\[\s\S]|[^'\\\n])*')'''
    r"|(?P<backtick>\x60)|(?P<brace>[{}])"
)
TEMPLATE_TOKEN = re.compile(r"\\[\s\S]|\x60|\$\{")
JS_ESCAPE = re.compile(r"\\(?:u\{([\da-fA-F]+)\}|u([\da-fA-F]{4})|x([\da-fA-F]{2})|([\s\S]))")
DOM_CALL = re.compile(r"(?<![\w$.])(?:\$|document\s*\.\s*getElementById)\s*\(\s*$")
DOM_CALL_END = re.compile(r"(?:\s|/\*[\s\S]*?\*/|//[^\n]*)*(?:,\s*)?\)")
DOM_ASSIGNMENT = re.compile(r"\.\s*id\s*=\s*$")
DOM_ASSIGNMENT_END = re.compile(r"(?=[ \t]*(?:[;},)]|//|$))", re.M)
API_PATH = re.compile(r"""\/api\/[^\s"'\x60?#$\{\}<>]*""")


def read(root, path):
    return (root / path).read_text(encoding="utf-8")


def unit_modules(root):
    return {path.stem.removeprefix("microduck-") for path in (root / "debian").glob("microduck-*.service")}


def check_systemd(root):
    errors = []
    modules = unit_modules(root)
    if not modules:
        errors.append("debian/microduck-*.service: no daemon units found")
    for mod in sorted(modules):
        unit = Path(f"debian/microduck-{mod}.service")
        required = {
            "Service": {
                "User": "microduck",
                "Group": "microduck",
                "RuntimeDirectory": f"microduck/{mod}",
                "RuntimeDirectoryMode": "0750",
                "UMask": "0007",
                "NoNewPrivileges": "yes",
            },
            "Install": {"WantedBy": "multi-user.target"},
        }
        directives = {}
        section = ""
        for line in read(root, unit).splitlines():
            line = line.strip()
            if line.startswith("[") and line.endswith("]"):
                section = line[1:-1]
            elif line and not line.startswith(("#", ";")) and "=" in line:
                key, _, value = line.partition("=")
                directives.setdefault((section, key), []).append(value)
        for section, keys in required.items():
            for key, value in keys.items():
                if directives.get((section, key)) != [value]:
                    errors.append(f"{unit.as_posix()}: [{section}] requires {key}={value}")
        commands = directives.get(("Service", "ExecStart"), [])
        if len(commands) != 1 or not re.fullmatch(r"/usr/libexec/microduck/[\w.-]+(?:\s+.*)?", commands[0]):
            errors.append(f"{unit.as_posix()}: [Service] requires ExecStart=/usr/libexec/microduck/<executable>")
        for dependency in (f"daemons/{mod}/CMakeLists.txt", f"debian/microduck-{mod}.install"):
            if not (root / dependency).is_file():
                errors.append(f"{dependency}: missing counterpart to {unit.as_posix()}")

    preset = Path("daemons/control/50-microduck-control.preset")
    service = "microduck-control.service"
    if not (root / preset).is_file():
        errors.append(f"{preset.as_posix()}: missing control preset")
        return errors
    entries = [line.split() for line in read(root, preset).splitlines()]
    first_match = next(
        (entry[0] for entry in entries if len(entry) >= 2 and entry[0] in {"enable", "disable", "ignore"}
         and fnmatchcase(service, entry[1])),
        None,
    )
    if ["disable", service] not in entries or first_match != "disable":
        errors.append(f"{preset.as_posix()}: requires effective 'disable {service}'")
    return errors


def check_sockets(root):
    declarations = []
    for kind, value, before, _, _ in literals(read(root, PATHS)):
        name = re.search(r"\b([A-Za-z_]\w*_SOCK)\s*(?:\[\s*\d*\s*\])?\s*=\s*$", before)
        if name and kind == "string":
            declarations.append((name[1], value))
    if not declarations:
        return [f"{PATHS.as_posix()}: no *_SOCK declarations found"]
    tree = ast.parse(read(root, SELFTEST), filename=str(SELFTEST))
    placeholders = {node.value for node in ast.walk(tree)
                    if isinstance(node, ast.Constant) and isinstance(node.value, str)}
    errors = [f"{SELFTEST.as_posix()}: missing @{name}@ declared in {PATHS.as_posix()}"
              for name, _ in declarations if f"@{name}@" not in placeholders]
    registered = {value for _, value in declarations}
    # robotd.cpp and robotctl combine the RUNTIME_DIRECTORY fallback /run/microduck/control
    # with control.sock. That override contains no hard-coded absolute socket filename.
    socket_literal = re.compile(r"""["'](/run/microduck/[^"'\s]+\.sock)["']""")
    for directory in ("libs", "daemons"):
        for path in sorted((root / directory).rglob("*")):
            relative = path.relative_to(root)
            if not path.is_file() or relative == PATHS:
                continue
            if path.suffix in {".py", ".cpp"} and path.name.startswith("test_"):
                continue
            if path.suffix not in {".hpp", ".cpp", ".py"} and (path.suffix or not path.name.endswith("ctl")):
                continue
            for line_number, line in enumerate(read(root, relative).splitlines(), 1):
                for value in socket_literal.findall(line):
                    if value not in registered:
                        errors.append(f"{relative.as_posix()}:{line_number}: unregistered socket {value}")
    return errors


def list_words(text):
    return {word for word in text.split() if re.fullmatch(r"[\w-]+", word)}


def cmake_source(root, path):
    return re.sub(r"(?m)^[ \t]*#.*|[ \t]+#.*", "", read(root, path))


def install_test_list(root, variable, body_marker):
    source = read(root, INSTALL_TEST).replace("\\\n", "")
    for items, body in re.findall(rf"(?m)^[ \t]*for {variable} in ([^;]+);\s*do\b([\s\S]*?)\bdone\b", source):
        if body_marker in body:
            return list_words(items)
    return set()


def completion_files(root):
    return sorted(path.relative_to(root) for path in (root / COMPLETIONS).iterdir() if path.is_file())


def check_completions(root):
    cmake_files = [root / "CMakeLists.txt", *(root / "daemons").glob("*/CMakeLists.txt"),
                   *(root / "libs").glob("*/CMakeLists.txt")]
    installed = set()
    for path in sorted(cmake_files):
        source = cmake_source(root, path)
        installed.update(re.findall(r"\bmicroduck_cli\s*\(\s*([\w-]+)", source, re.I))
        for items in re.findall(r"\binstall\s*\(\s*(?:PROGRAMS|TARGETS)\s+([^)]+)\)", source, re.I):
            targets = re.split(r"\s+(?:DESTINATION|EXPORT|RUNTIME|LIBRARY|ARCHIVE|COMPONENT)\b",
                               items, maxsplit=1, flags=re.I)[0]
            installed.update(token.strip('"').rsplit("/", 1)[-1] for token in targets.split())
    checked = install_test_list(root, "cmd", 'bash -n "$comp"')
    files = completion_files(root)
    errors = [] if files else [f"{COMPLETIONS.as_posix()}: no completion files found"]
    for path in files:
        if path.name not in installed:
            errors.append(f"{path.as_posix()}: no CLI registered in CMake install or microduck_cli targets")
        if path.name not in checked:
            errors.append(f"{INSTALL_TEST.as_posix()}: completion loop is missing {path.as_posix()}")
    return errors


def find_bash():
    if os.name != "nt":
        return shutil.which("bash")
    # System32/bash.exe is a WSL launcher. Use native Git Bash with Windows paths.
    git = shutil.which("git")
    candidates = [Path(git).resolve().parent.parent / "bin/bash.exe"] if git else []
    candidates.extend(
        Path(directory) / "Git/bin/bash.exe"
        for name in ("ProgramFiles", "ProgramFiles(x86)") if (directory := os.environ.get(name))
    )
    if bash := shutil.which("bash"):
        if not Path(bash).resolve().is_relative_to(Path(os.environ["SystemRoot"]).resolve()):
            candidates.append(Path(bash))
    for candidate in candidates:
        if candidate.is_file():
            probe = subprocess.run(
                [str(candidate), "-c", "exit 0"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            )
            if probe.returncode == 0:
                return str(candidate)
    return None


def check_syntax(command, source, label):
    result = subprocess.run([*command, str(source)], capture_output=True, encoding="utf-8", errors="replace")
    if result.returncode:
        detail = (result.stderr or result.stdout).strip().replace(str(source), label)
        return [f"{label}: {detail or f'exit {result.returncode}'}"]
    return []


def check_bash_syntax(root, bash):
    return [error for path in completion_files(root)
            for error in check_syntax([bash, "-n"], root / path, path.as_posix())]


class PageParser(HTMLParser):
    def __init__(self):
        super().__init__()
        self.ids = set()
        self.duplicates = []
        self.assets = []
        self.scripts = []
        self.inline = None

    def handle_starttag(self, tag, attrs):
        asset_attr = {"script": "src", "link": "href"}.get(tag)
        line, _ = self.getpos()
        for name, value in attrs:
            if name == "id" and value is not None:
                if value in self.ids:
                    self.duplicates.append((line, value))
                self.ids.add(value)
            if name == asset_attr and value and value.startswith("/static/"):
                self.assets.append((line, value))
        if tag == "script" and not any(name == "src" for name, _ in attrs):
            self.inline = (line, [])

    def handle_data(self, data):
        if self.inline is not None:
            self.inline[1].append(data)

    def handle_endtag(self, tag):
        if tag == "script" and self.inline is not None:
            line, chunks = self.inline
            self.scripts.append((line, "".join(chunks)))
            self.inline = None


def page(root):
    parser = PageParser()
    parser.feed(read(root, STATIC / "index.html"))
    parser.close()
    return parser


def literals(source, start=0, *, template_expression=False):
    """Yield string literals and template text, including calls inside interpolations."""
    depth = 0
    pieces = []
    while token := SOURCE_TOKEN.search(source, start):
        pieces.append(source[start:token.start()])
        start = token.end()
        if token.lastgroup == "comment":
            pieces.append(" ")
            continue
        if token.lastgroup == "brace":
            if template_expression and token[0] == "}" and depth == 0:
                return start
            depth += 1 if token[0] == "{" else -1
            pieces.append(token[0])
            continue
        if token.lastgroup == "backtick":
            start, value = yield from template_text(source, start)
            yield "template", value, "".join(pieces), token.start(), start
        else:
            yield "string", token[0][1:-1], "".join(pieces), token.start(), start
        pieces.clear()
    return len(source)


def template_text(source, start):
    pieces = []
    position = start
    while marker := TEMPLATE_TOKEN.search(source, position):
        position = marker.end()
        if marker[0].startswith("\\"):
            continue
        pieces.append(source[start:marker.start()])
        if marker[0] == "\x60":
            return position, "".join(pieces)
        position = yield from literals(source, position, template_expression=True)
        pieces.append("${…}")
        start = position
    return len(source), "".join(pieces)


def decoded_js_string(value):
    escapes = {"n": "\n", "r": "\r", "t": "\t", "b": "\b", "f": "\f", "v": "\v", "0": "\0", "\n": ""}

    def replace(match):
        number = match[1] or match[2] or match[3]
        if number:
            codepoint = int(number, 16)
            return chr(codepoint) if codepoint <= 0x10FFFF else match[0]
        return escapes.get(match[4], match[4])

    return JS_ESCAPE.sub(replace, value)


def api_routes(root):
    exact, prefixes = set(), set()
    for kind, value, before, _, _ in literals(read(root, WEB)):
        if kind != "string" or not value.startswith("/api/"):
            continue
        if re.search(r"\bpath\s*==\s*$", before):
            exact.add(value)
        else:
            prefix = re.search(r"\bpath\s*\.\s*substr\s*\(\s*0\s*,\s*(\d+)\s*\)\s*==\s*$", before)
            if prefix and int(prefix[1]) == len(value):
                prefixes.add(value)
    return exact, tuple(sorted(prefixes))


def check_frontend(root):
    index = (STATIC / "index.html").as_posix()
    html = page(root)
    errors = [f"{index}:{line}: duplicate HTML id {value!r}" for line, value in html.duplicates]
    static_root = (root / STATIC).resolve()
    for line, url in html.assets:
        asset = (static_root / unquote(urlsplit(url).path.removeprefix("/static/"))).resolve()
        if not asset.is_relative_to(static_root) or not asset.is_file():
            errors.append(f"{index}:{line}: missing static asset {url}")

    exact, prefixes = api_routes(root)
    ids = html.ids.copy()
    references = []
    for path in SCRIPTS:
        source = read(root, path)
        for kind, raw, before, start, end in literals(source):
            value = decoded_js_string(raw)
            line = source.count("\n", 0, start) + 1
            label = f"{path.as_posix()}:{line}"
            if kind == "string" and DOM_CALL.search(before) and DOM_CALL_END.match(source, end):
                references.append((label, value))
            elif DOM_ASSIGNMENT.search(before) and "${" not in value and DOM_ASSIGNMENT_END.match(source, end):
                ids.add(value)
            if re.search(r"<[a-zA-Z][\w:-]*(?=\s|/?>)", value):
                fragment = PageParser()
                fragment.feed(value)
                ids.update(value for value in fragment.ids if "${" not in value)
            for route in API_PATH.findall(value):
                if route != "/api/" and route not in exact and not route.startswith(prefixes):
                    errors.append(f"{label}: unregistered API route {route} in {WEB.as_posix()}")
    errors.extend(f"{label}: missing DOM id {value!r}" for label, value in references if value not in ids)
    return errors


def check_js_syntax(root, node):
    errors = []
    for path in SCRIPTS:
        errors.extend(check_syntax([node, "--check"], root / path, path.as_posix()))
    index = STATIC / "index.html"
    with tempfile.TemporaryDirectory() as temp:
        for line, script in page(root).scripts:
            path = Path(temp) / "inline.js"
            path.write_text("\n" * (line - 1) + script, encoding="utf-8")
            errors.extend(check_syntax([node, "--check"], path, index.as_posix()))
    return errors


def check_modules(root):
    cmake = Path("CMakeLists.txt")
    match = re.search(r"\bforeach\s*\(\s*mod\s+([^)]+)\)", cmake_source(root, cmake), re.I)
    modules = list_words(match[1]) if match else set()
    if not modules:
        return [f"{cmake.as_posix()}: missing foreach(mod ...) daemon module list"]
    tree = ast.parse(read(root, SELFTEST), filename=str(SELFTEST))
    checked = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            if service := re.fullmatch(r"microduck-([\w-]+)(?:\.service)?", node.value):
                checked.add(service[1])
        if isinstance(node, ast.ListComp) and isinstance(node.elt, ast.JoinedStr):
            parts = node.elt.values
            if (len(parts) == 3 and isinstance(parts[0], ast.Constant) and parts[0].value == "microduck-"
                    and isinstance(parts[1], ast.FormattedValue) and isinstance(parts[1].value, ast.Name)
                    and isinstance(parts[2], ast.Constant) and parts[2].value == ".service"):
                for generator in node.generators:
                    if (isinstance(generator.target, ast.Name) and generator.target.id == parts[1].value.id
                            and isinstance(generator.iter, (ast.List, ast.Tuple))):
                        checked.update(item.value for item in generator.iter.elts
                                       if isinstance(item, ast.Constant) and isinstance(item.value, str))
    installed = install_test_list(root, "name", '"microduck-$name"')
    units = unit_modules(root)
    errors = [f"debian/microduck-{mod}.service: missing unit" for mod in sorted(modules - units)]
    errors.extend(f"{cmake.as_posix()}: unit microduck-{mod}.service is missing from foreach(mod ...)"
                  for mod in sorted(units - modules))
    errors.extend(f"{SELFTEST.as_posix()}: missing module {mod}" for mod in sorted(modules - checked))
    errors.extend(f"{INSTALL_TEST.as_posix()}: service loop is missing module {mod}" for mod in sorted(modules - installed))
    return errors


def check_credentials(root):
    if not (root / ".git").exists() and not shutil.which("git"):
        return None
    in_git = subprocess.run(["git", "-C", str(root), "rev-parse", "--is-inside-work-tree"], capture_output=True)
    if in_git.returncode or in_git.stdout.strip() != b"true":
        if (root / ".git").exists():
            return [".git: Git could not inspect the worktree"]
        return None
    listed = subprocess.check_output(["git", "-C", str(root), "ls-files", "-z"])
    errors = []
    for name in filter(None, map(os.fsdecode, listed.split(b"\0"))):
        path = Path(name)
        if path.name.casefold() in {"端侧账号.txt", "secrets.env"} or path.suffix.casefold() in {".pem", ".key"}:
            errors.append(f"{name}: tracked credential filename")
    return errors


def check_governance(root):
    errors = []
    agents = Path("AGENTS.md")
    if not (root / agents).is_file():
        errors.append("AGENTS.md: missing repository agent governance document")
    else:
        content = read(root, agents)
        for token in ("tools/dev/verify.ps1", "tools/ci/view-e2e.py", "tools/board/hil_bench.py", "0.2.0"):
            if token not in content:
                errors.append(f"AGENTS.md: missing required governance reference {token!r}")
    pr_template = Path(".github/pull_request_template.md")
    if not (root / pr_template).is_file():
        errors.append(".github/pull_request_template.md: missing PR governance checklist")
    elif "AGENTS.md" not in read(root, pr_template):
        errors.append(".github/pull_request_template.md: must reference AGENTS.md")
    return errors


def report(label, check, *args):
    try:
        errors = check(*args)
    except (OSError, ValueError, SyntaxError, subprocess.SubprocessError) as error:
        errors = [str(error)]
    if errors is None:
        print(f"SKIP {label} (not a Git worktree)", flush=True)
        return False
    print(f"{'FAIL' if errors else 'PASS'} {label}", flush=True)
    for error in errors:
        print(f"  {error}", flush=True)
    return bool(errors)


def report_syntax(label, check, root, tool, name, strict):
    if tool:
        return report(label, check, root, tool)
    print(f"{'FAIL' if strict else 'SKIP'} {label} ({name} unavailable)", flush=True)
    return strict


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--strict", action="store_true", help="require Bash and Node.js")
    args = parser.parse_args()
    root = args.root.resolve()
    failed = report("systemd units", check_systemd, root)
    failed |= report("socket paths", check_sockets, root)
    failed |= report("CLI completion registration", check_completions, root)
    failed |= report_syntax("Bash completion syntax", check_bash_syntax, root, find_bash(), "bash", args.strict)
    failed |= report("frontend DOM and API contracts", check_frontend, root)
    failed |= report_syntax("frontend JavaScript syntax", check_js_syntax, root, shutil.which("node"), "node", args.strict)
    failed |= report("daemon module alignment", check_modules, root)
    failed |= report("governance documents", check_governance, root)
    failed |= report("tracked credentials", check_credentials, root)
    return int(failed)


if __name__ == "__main__":
    raise SystemExit(main())
