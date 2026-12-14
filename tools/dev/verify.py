#!/usr/bin/env python3
"""Run the fast local checks or build and test a worktree on a MicroDuck board."""

import argparse
import os
import shlex
import shutil
import subprocess
import sys
import tarfile
import time
from collections import Counter
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[2]
PYTHON_CLIS = ("daemons/cam/camctl", "daemons/gamepad/gamepadctl", "daemons/control/robotctl", "daemons/tof/tofctl")


def git_paths(*args, valid_codes=(0,)):
    result = subprocess.run(["git", *args], stdout=subprocess.PIPE)
    if result.returncode not in valid_codes:
        result.check_returncode()
    return [os.fsdecode(path) for path in result.stdout.split(b"\0") if path]


def step(number, label, command, *, absent="", required=False):
    start = time.monotonic()
    if command:
        print(f"Step {number} - {label}", flush=True)
        try:
            code = subprocess.run(command).returncode
        except OSError as error:
            print(error, flush=True)
            code = 1
        status = "FAIL" if code else "PASS"
        detail = f"exit {code}"
    else:
        status = "FAIL" if required else "SKIP"
        detail = absent
    print(f"[{status}] Step {number} - {label} ({time.monotonic() - start:.2f} s, {detail})", flush=True)
    return status


def shellcheck_command(shellcheck):
    if shellcheck is None:
        return None
    # Match the CI list and include new, non-ignored worktree scripts.
    paths = git_paths("ls-files", "-co", "--exclude-standard", "-z", "--",
                      "*.sh", "debian/*.post*", "tools/completions/*")
    paths += git_paths("grep", "--untracked", "--exclude-standard", "-Ilz", "-E",
                       r"^#!.*(ba|da|k|z)?sh([[:space:]]|$)", "--", ":(exclude,glob)**/端侧账号.txt",
                       valid_codes=(0, 1))
    return [shellcheck, "-x", *sorted({path for path in paths if Path(path).is_file()})]


def verify_local(strict, view_e2e=False, url=None):
    start = time.monotonic()
    python_files = git_paths("ls-files", "-co", "--exclude-standard", "-z", "--", "*.py")
    sources = sorted({path for path in python_files if Path(path).is_file()} | set(PYTHON_CLIS))
    python = [sys.executable, "-X", "utf8"]
    arch = [*python, "tools/ci/arch-check.py"]
    if strict:
        arch.append("--strict")
    ruff = []
    if executable := shutil.which("ruff"):
        ruff = [executable]
    elif uvx := shutil.which("uvx"):
        ruff = [uvx, "ruff"]

    results = Counter()
    results[step(1, "Architecture and frontend", arch)] += 1
    results[step(2, "Python unit tests", [*python, "-m", "unittest", "discover", "-s", "tests",
                                          "-p", "test_*.py", "-v"])] += 1
    results[step(3, f"Ruff ({len(sources)} files)", [*ruff, "check", "--config", "ruff.toml", *sources] if ruff else None,
                 absent="ruff/uvx unavailable. Install with: python -m pip install ruff", required=True)] += 1
    results[step(4, f"Python bytecode ({len(sources)} files)", [*python, "-m", "py_compile", *sources])] += 1
    shell = shellcheck_command(shutil.which("shellcheck"))
    results[step(5, "ShellCheck", shell, absent="shellcheck unavailable")] += 1
    if view_e2e or url:
        command = [*python, "tools/ci/view-e2e.py"]
        if url:
            command.extend(("--url", url))
        results[step(6, "View E2E", command)] += 1

    print("\nTotal  PASS  FAIL  SKIP  Seconds")
    print(f"{sum(results.values()):>5}  {results['PASS']:>4}  {results['FAIL']:>4}  {results['SKIP']:>4}"
          f"  {time.monotonic() - start:>7.2f}", flush=True)
    return int(results["FAIL"] > 0)


def sync_paths():
    for name in sorted(set(git_paths("ls-files", "-co", "--exclude-standard", "-z"))):
        path = PurePosixPath(name)
        if any(part == "out" or part.startswith("build") for part in path.parts[:-1]):
            continue
        basename = path.name.casefold()
        if basename in {"端侧账号.txt", "secrets.env", "board.local.env", ".env.local"}:
            continue
        if basename.endswith((".deb", ".pem", ".key", ".secret")) or ".img" in basename:
            continue
        local = ROOT / name
        if local.is_file() or local.is_symlink():
            yield name


def sync(ssh, prepare):
    executable = set()
    if os.name == "nt":
        for entry in git_paths("ls-files", "--stage", "-z"):
            header, _, name = entry.partition("\t")
            if header.startswith("100755 "):
                executable.add(name)

    def preserve_executable(info):
        # Windows tar modes do not include the Git index's executable bit.
        if info.name in executable:
            info.mode |= 0o111
        return info

    with subprocess.Popen([*ssh, prepare + 'tar -xf - -C "$dir"'], stdin=subprocess.PIPE) as process:
        try:
            with process.stdin as stream, tarfile.open(fileobj=stream, mode="w|") as archive:
                for name in sync_paths():
                    archive.add(ROOT / name, arcname=name, recursive=False, filter=preserve_executable)
        except BrokenPipeError:
            return process.wait() or 1
        return process.wait()


def verify_remote(args):
    ssh = ["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "--", args.remote]
    if subprocess.run([*ssh, "true"], stdin=subprocess.DEVNULL).returncode:
        print("[FAIL] SSH probe. Configure key-based login with ssh-copy-id or add your public key to ~/.ssh/authorized_keys.",
              flush=True)
        return 1
    print("[PASS] SSH probe (BatchMode=yes)", flush=True)
    prepare = (
        f"set -eu\ndir=$(realpath -m -- {shlex.quote(args.remote_dir)})\n"
        'case "$dir" in /|/usr|/usr/*|/etc|/etc/*) echo "Choose a temporary build directory" >&2; exit 1;; esac\n'
    )
    print("[RUN] Synchronize worktree", flush=True)
    if sync(ssh, prepare + 'mkdir -p -- "$dir"\n'):
        print("[FAIL] Synchronize worktree", flush=True)
        return 1
    print("[PASS] Synchronize worktree", flush=True)

    build = 'cmake -S "$dir" -B "$dir/build" -DCMAKE_BUILD_TYPE=Debug'
    if args.no_voice:
        build += " -DMICRODUCK_BUILD_VOICE=OFF -DMICRODUCK_BUILD_LOCAL_ASR=OFF"
    else:
        # Reset the cache after a previous --no-voice run in the same directory.
        build += " -DMICRODUCK_BUILD_VOICE=ON"
    build += '\ncmake --build "$dir/build" -j2\nctest --test-dir "$dir/build" --output-on-failure --no-tests=error'
    status = step(1, "Remote CMake and CTest", [*ssh, prepare + build])
    if status == "PASS" and args.selftest:
        status = step(2, "Remote offline selftest", [*ssh, "sudo -n -u microduck microduck-selftest --offline"])
    return int(status == "FAIL")


def main():
    if sys.version_info < (3, 11):
        print("[FAIL] Python 3.11+ is required.", file=sys.stderr)
        return 1
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--fast", "-Fast", action="store_true", help="run local checks even if MICRODUCK_BOARD_HOST is set")
    mode.add_argument("--remote", "-Remote", metavar="USER@HOST", help="use key-based SSH (or set MICRODUCK_BOARD_HOST)")
    parser.add_argument("--remote-dir", "-RemoteDir", default="/tmp/microduck-fast")
    parser.add_argument("--no-voice", "-NoVoice", action="store_true", help="disable voice and local ASR in the remote build")
    parser.add_argument("--selftest", "-Selftest", action="store_true", help="run the installed offline board selftest")
    parser.add_argument("--strict", "-Strict", action="store_true", help="require Bash and Node.js in local mode")
    parser.add_argument("--view-e2e", "-ViewE2E", action="store_true", help="also run the headless browser tests")
    parser.add_argument("--url", "-Url", help="run the browser smoke test read-only against this URL")
    parser.add_argument("--hil", "-Hil", action="store_true", help="run board HIL and the read-only view smoke test")
    parser.add_argument("--baseline", "-Baseline", type=Path, help="compare HIL metrics with this earlier JSON report")
    args = parser.parse_args()
    if not args.fast and not args.remote and not (args.view_e2e or args.url):
        args.remote = os.environ.get("MICRODUCK_BOARD_HOST")
    if args.remote and (args.view_e2e or args.url):
        parser.error("browser E2E is a local verification option")
    if args.hil and not args.remote:
        parser.error("--hil requires --remote or MICRODUCK_BOARD_HOST")
    if args.baseline and not args.hil:
        parser.error("--baseline requires --hil")
    if args.remote and not args.hil and not PurePosixPath(args.remote_dir).is_absolute():
        parser.error("--remote-dir must be an absolute path on the board")
    baseline = args.baseline.resolve() if args.baseline else None
    os.chdir(ROOT)
    try:
        if args.hil:
            command = [sys.executable, "-X", "utf8", "tools/board/hil_bench.py", "--remote", args.remote, "--with-view-e2e"]
            if baseline:
                command.extend(("--baseline", str(baseline)))
            return int(step(1, "Board HIL and read-only view smoke", command) == "FAIL")
        if args.remote:
            return verify_remote(args)
        return verify_local(args.strict or os.name != "nt", args.view_e2e, args.url)
    except (OSError, subprocess.SubprocessError, tarfile.TarError) as error:
        print(f"[FAIL] {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
