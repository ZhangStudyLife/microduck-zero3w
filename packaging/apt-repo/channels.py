"""Stage tested Debian archives or promote the signed testing channel to stable."""

import argparse
import hashlib
import re
import shutil
import subprocess
import tempfile
import time
from email.parser import Parser
from http.client import IncompleteRead
from pathlib import Path
from urllib.error import HTTPError, URLError
from urllib.parse import quote
from urllib.request import urlopen


HERE = Path(__file__).resolve().parent
META = "microduck-zero3w-full"


def candidate_version(upstream, tag):
    match = re.fullmatch(rf"v{re.escape(upstream)}-rc\.([1-9][0-9]*)", tag)
    if not match:
        raise ValueError(f"{tag} is not a candidate tag for {upstream}")
    number = match[1]
    return upstream if number == "1" else f"{upstream}+build{number}"


def later(first, second):
    return subprocess.run(["dpkg", "--compare-versions", first, "gt", second]).returncode == 0


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def fetch(url, name, directory):
    for attempt in range(3):
        try:
            with urlopen(f"{url.rstrip('/')}/{quote(name)}", timeout=90) as source:
                with (directory / name).open("wb") as target:
                    shutil.copyfileobj(source, target)
                    length = source.headers.get("Content-Length")
                    if length is not None and target.tell() != int(length):
                        raise IncompleteRead(b"")
            return
        except HTTPError as error:
            if attempt == 2 or (error.code not in (408, 429) and error.code < 500):
                raise
        except (URLError, TimeoutError, ConnectionError, IncompleteRead) as error:
            if attempt == 2 or isinstance(getattr(error, "reason", None), FileNotFoundError):
                raise
        time.sleep(attempt + 1)


def verify_signature(directory, key):
    gpg = ["gpgv", "--keyring", str(key.resolve())]
    cleartext = subprocess.check_output([*gpg, "--output", "-", directory / "InRelease"])
    if cleartext != (directory / "Release").read_bytes():
        raise ValueError("Release differs from the signed InRelease")
    subprocess.run([*gpg, directory / "Release.gpg", directory / "Release"], check=True)
    return Parser().parsestr(cleartext.decode())


def packages(directory):
    return [Parser().parsestr(entry) for entry in
            (directory / "Packages").read_text().strip().split("\n\n")]


def fetch_inrelease(url, directory, optional):
    try:
        fetch(url, "InRelease", directory)
    except (HTTPError, URLError) as error:
        if optional and (getattr(error, "code", None) == 404 or
                         isinstance(error.reason, FileNotFoundError)):
            return False
        raise
    return True


def snapshot(stable, testing):
    candidate = testing / "InRelease"
    return sha256(stable / "InRelease") + ":" + (sha256(candidate) if candidate.exists() else "-")


def live_snapshot(url):
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        testing = root / "testing"
        testing.mkdir()
        fetch_inrelease(url, root, optional=False)
        fetch_inrelease(f"{url.rstrip('/')}/testing", testing, optional=True)
        return snapshot(root, testing)


def mirror(url, directory, key, optional=False):
    directory.mkdir()
    if not fetch_inrelease(url, directory, optional):
        return None
    for name in ("Release", "Release.gpg"):
        fetch(url, name, directory)
    release = verify_signature(directory, key)
    checksums = {name: digest for digest, _, name in
                 (row.split() for row in release["SHA256"].splitlines() if row.strip())}
    for name in ("Packages", "Packages.gz"):
        fetch(url, name, directory)
        if sha256(directory / name) != checksums[name]:
            raise ValueError(f"{name} differs from the signed Release")
    for package in packages(directory):
        name = package["Filename"].removeprefix("./")
        if Path(name).name != name or not name.endswith(".deb"):
            raise ValueError(f"expected a flat APT archive, got {name}")
        fetch(url, name, directory)
        if sha256(directory / name) != package["SHA256"]:
            raise ValueError(f"{name} differs from the signed Packages index")
    return release


def index(directory, fields, key):
    subprocess.run(["sh", HERE / "build-repo.sh", directory], check=True)
    with (directory / "Release").open("a") as release:
        for name, value in fields.items():
            print(f"{name}: {value}", file=release)
    gpg = ["gpg", "--batch", "--yes", "--digest-algo", "SHA256"]
    subprocess.run([*gpg, "--clearsign", "-o", directory / "InRelease", directory / "Release"], check=True)
    subprocess.run([*gpg, "--armor", "--detach-sign", "-o", directory / "Release.gpg", directory / "Release"], check=True)
    verify_signature(directory, key)


def newest(records):
    result = {}
    for record in records:
        name = record["Package"]
        if name not in result or later(record["Version"], result[name]["Version"]):
            result[name] = record
    return result


def check_shared(source, stable):
    for deb in source.glob("*.deb"):
        published = stable / deb.name
        if published.exists() and sha256(published) != sha256(deb):
            raise ValueError(f"different bytes already published for {deb.name}")


def reuse_published(current, previous, url, key):
    # A fixed-version runtime or model can first appear in an earlier RC.
    vendor = {p for pattern in ("microduck-speech-runtime*.deb", "microduck-voice-models_*.deb", "microduck-asr-default_*.deb")
              for p in current.glob(pattern)}
    missing = []
    for deb in vendor:
        if (previous / deb.name).exists():
            shutil.copyfile(previous / deb.name, deb)
        else:
            missing.append(deb)
    if missing:
        with tempfile.TemporaryDirectory() as work:
            channel = Path(work) / "testing"
            if mirror(f"{url.rstrip('/')}/testing", channel, key, optional=True):
                for deb in missing:
                    if (channel / deb.name).exists():
                        shutil.copyfile(channel / deb.name, deb)


def prepare(args):
    site, key = args.site.resolve(), args.key.resolve()
    stable = mirror(args.url, site, key)
    current = newest(packages(site))
    stable_version = current[META]["Version"]
    staging = args.tag != f"v{args.upstream}"
    with tempfile.TemporaryDirectory(dir=site.parent) as work:
        testing = Path(work) / "testing"
        prior = mirror(f"{args.url.rstrip('/')}/testing", testing, key, optional=staging)
        source_snapshot = snapshot(site, testing)
        if staging:
            version = candidate_version(args.upstream, args.tag)
            if not later(args.upstream, stable_version):
                raise ValueError(f"{args.upstream} is already stable or superseded")
            if not args.debs or not args.debs.is_dir():
                raise ValueError("candidate packages required")
            if prior and prior["X-MicroDuck-Tag"] == args.tag:
                if prior["X-MicroDuck-Commit"] != args.commit:
                    raise ValueError("candidate tag moved to a different commit")
                if {p.name for p in args.debs.glob("*.deb")} != {p.name for p in testing.glob("*.deb")}:
                    raise ValueError("the archive list for this published tag changed")
                check_shared(args.debs, testing)
            else:
                if prior and not later(version, prior["Version"]):
                    raise ValueError("a newer candidate is already published")
                check_shared(args.debs, site)
                check_shared(args.debs, testing)
                shutil.rmtree(testing)
                testing.mkdir()
                for deb in args.debs.glob("*.deb"):
                    shutil.copyfile(deb, testing / deb.name)
                index(testing, {"Suite": "testing", "NotAutomatic": "yes", "Version": version,
                                "X-MicroDuck-Tag": args.tag, "X-MicroDuck-Commit": args.commit}, key)
        else:
            version = candidate_version(args.upstream, prior["X-MicroDuck-Tag"])
            if prior["X-MicroDuck-Commit"] != args.commit or prior["Version"] != version:
                raise ValueError("formal tag and signed candidate do not match")
            if later(stable_version, version):
                raise ValueError("a newer stable version is already published")
            check_shared(testing, site)
            if version == stable_version:
                if stable["X-MicroDuck-Commit"] != args.commit:
                    raise ValueError("this version is already stable at a different commit")
            else:
                # Retain the newest previously published version of every package for rollback.
                keep = {Path(entry["Filename"]).name for entry in current.values()}
                for deb in site.glob("*.deb"):
                    if deb.name not in keep:
                        deb.unlink()
                for deb in testing.glob("*.deb"):
                    shutil.copyfile(deb, site / deb.name)
                index(site, {"Version": version, "X-MicroDuck-Tag": args.tag,
                             "X-MicroDuck-Commit": args.commit}, key)
        if {p["Version"] for p in packages(testing) if p["Package"] == META} != {version}:
            raise ValueError(f"testing must contain {META} at exactly {version}")
        if not staging:
            for deb in testing.glob("*.deb"):
                if sha256(site / deb.name) != sha256(deb):
                    raise ValueError(f"stable archive differs from testing: {deb.name}")
        testing.rename(site / "testing")
    shutil.copyfile(key, site / "microduck.gpg")
    shutil.copyfile(HERE / "index.html", site / "index.html")
    (site / ".nojekyll").touch()
    target_snapshot = snapshot(site, site / "testing")
    if args.deploy_marker:
        if not re.fullmatch(r"[\w-][\w.-]*", args.deploy_marker):
            raise ValueError("expected a deployment marker filename")
        # The fresh mirror only carries signed APT files, so old markers expire.
        meta = site / "meta"
        meta.mkdir()
        (meta / args.deploy_marker).write_text(target_snapshot + "\n")
    print(f"version={version}")
    print(f"source_snapshot={source_snapshot}")
    print(f"target_snapshot={target_snapshot}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("snapshot").add_argument("url")
    reuse = commands.add_parser("reuse-vendors")
    reuse.add_argument("current", type=Path)
    reuse.add_argument("previous", type=Path)
    reuse.add_argument("url")
    build = commands.add_parser("prepare")
    for sub in (commands.add_parser("version"), build):
        sub.add_argument("upstream")
        sub.add_argument("tag")
    build.add_argument("commit")
    build.add_argument("url")
    build.add_argument("site", type=Path)
    for sub in (reuse, build):
        sub.add_argument("--key", type=Path, default=HERE / "microduck.gpg")
    build.add_argument("--debs", type=Path)
    build.add_argument("--deploy-marker")
    options = parser.parse_args()
    if options.command == "version":
        print(candidate_version(options.upstream, options.tag))
    elif options.command == "snapshot":
        print(live_snapshot(options.url))
    elif options.command == "reuse-vendors":
        reuse_published(options.current, options.previous, options.url, options.key)
    else:
        prepare(options)
