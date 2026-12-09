#!/usr/bin/python3
"""Install one optional ASR profile with verified mirrors, fallback URLs, or local files."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

DEFAULT_HF_MIRRORS = ("https://hf-mirror.com",)
DEFAULT_ARCHIVE_BASES = (
    "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models",
)
MIRRORS_CONF = Path("/etc/microduck/asr-mirrors.conf")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def load_mirror_config(path=MIRRORS_CONF):
    hf_mirrors = []
    archive_bases = []
    if not path.is_file():
        return hf_mirrors, archive_bases
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("hf="):
            hf_mirrors.append(line[3:].strip().rstrip("/"))
        elif line.startswith("archive="):
            archive_bases.append(line[8:].strip().rstrip("/"))
        else:
            url = line.rstrip("/")
            if "hf-mirror" in url or "huggingface" in url:
                hf_mirrors.append(url)
            else:
                archive_bases.append(url)
    return hf_mirrors, archive_bases


def curl_download(url, dest, timeout):
    cmd = [
        "curl",
        "--fail",
        "--location",
        "--continue-at",
        "-",
        "--connect-timeout",
        str(timeout),
        "--retry",
        "2",
        "--output",
        str(dest),
        url,
    ]
    subprocess.run(cmd, check=True)


def install_from_directory(src_dir, files, work):
    for name, (src_name, expected_sha) in files.items():
        candidates = [src_dir / name, src_dir / src_name]
        found = next((p for p in candidates if p.is_file()), None)
        if not found:
            raise FileNotFoundError(f"Missing {name} (or {src_name}) in {src_dir}")
        dest = work / name
        shutil.copyfile(found, dest)
        if digest(dest) != expected_sha:
            raise ValueError(f"SHA-256 mismatch: {name}")
        dest.chmod(0o644)


def extract_verified_archive(archive_path, files, work):
    wanted = {}
    for dst_name, (src_name, expected_sha) in files.items():
        wanted[dst_name] = (src_name, expected_sha)
    remaining = dict(wanted)

    with tarfile.open(archive_path, "r:*") as bundle:
        for member in bundle:
            if not member.isfile():
                continue
            member_base = Path(member.name).name
            matched_dst = None
            for dst_name, (src_name, _) in remaining.items():
                if member_base == src_name or member_base == dst_name:
                    matched_dst = dst_name
                    break
            if not matched_dst:
                continue
            _, expected_sha = remaining.pop(matched_dst)
            out_path = work / matched_dst
            with bundle.extractfile(member) as source, out_path.open("wb") as dest:
                shutil.copyfileobj(source, dest)
            if digest(out_path) != expected_sha:
                raise ValueError(f"SHA-256 mismatch: {matched_dst}")
            out_path.chmod(0o644)
            if not remaining:
                break

    if remaining:
        raise ValueError("Missing archive members: " + ", ".join(sorted(remaining)))


def download_hf_files(base_url, hf_repo, files, work, timeout):
    base = base_url.rstrip("/")
    for name, (src_name, expected_sha) in files.items():
        url = f"{base}/{hf_repo}/resolve/main/{src_name}"
        dest = work / name
        print(f"Downloading {name} from {base}/{hf_repo} ...", flush=True)
        curl_download(url, dest, timeout)
        if digest(dest) != expected_sha:
            dest.unlink(missing_ok=True)
            raise ValueError(f"SHA-256 mismatch: {name} from {url}")
        dest.chmod(0o644)


def build_sources(spec, mirror=None, direct_url=None, no_mirror=False, conf_path=MIRRORS_CONF):
    sources = []
    if direct_url:
        sources.append(("archive", direct_url))
        return sources

    conf_hf, conf_archive = load_mirror_config(conf_path)
    env_mirror = os.environ.get("MICRODUCK_ASR_MIRROR", "").strip()
    override = (mirror or env_mirror).strip().rstrip("/")

    hf_repo = spec.get("hf_repo")
    archive = spec["archive"]

    if override:
        if hf_repo and ("hf-mirror" in override or "huggingface" in override):
            sources.append(("hf", override, hf_repo))
        elif hf_repo:
            sources.append(("hf", override, hf_repo))
            sources.append(("archive", f"{override}/{archive}"))
        else:
            sources.append(("archive", f"{override}/{archive}"))
        return sources

    if hf_repo and not no_mirror:
        for base in conf_hf:
            sources.append(("hf", base, hf_repo))
        for base in DEFAULT_HF_MIRRORS:
            if base not in conf_hf:
                sources.append(("hf", base, hf_repo))

    for base in conf_archive:
        sources.append(("archive", f"{base}/{archive}"))
    for base in DEFAULT_ARCHIVE_BASES:
        if base not in conf_archive:
            sources.append(("archive", f"{base}/{archive}"))
    return sources


def install(profile, spec, directory, *, mirror=None, direct_url=None, from_path=None, timeout=10, no_mirror=False, conf_path=MIRRORS_CONF):
    target = directory / profile
    files = spec["files"]
    if all((target / name).is_file() and digest(target / name) == sha for name, (_, sha) in files.items()):
        print(f"{profile}: verified {len(files)} installed files")
        return

    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as work_dir:
        work = Path(work_dir)
        if from_path is not None:
            src = Path(from_path)
            if src.is_dir():
                install_from_directory(src, files, work)
            elif src.is_file():
                extract_verified_archive(src, files, work)
            else:
                raise SystemExit(f"Local source not found: {src}")
        else:
            sources = build_sources(
                spec,
                mirror=mirror,
                direct_url=direct_url,
                no_mirror=no_mirror,
                conf_path=conf_path,
            )
            errors = []
            succeeded = False
            for entry in sources:
                kind = entry[0]
                try:
                    for name in files:
                        (work / name).unlink(missing_ok=True)
                    if kind == "hf":
                        _, base, hf_repo = entry
                        download_hf_files(base, hf_repo, files, work, timeout)
                    else:
                        _, url = entry
                        archive_name = spec["archive"]
                        archive_file = work / archive_name
                        print(f"Downloading {archive_name} from {url} ...", flush=True)
                        curl_download(url, archive_file, timeout)
                        extract_verified_archive(archive_file, files, work)
                        archive_file.unlink(missing_ok=True)
                    succeeded = True
                    break
                except (subprocess.CalledProcessError, OSError, ValueError, tarfile.TarError) as exc:
                    errors.append(f"{entry[1]}: {exc}")
                    print(f"Source failed ({entry[1]}): {exc}", file=sys.stderr)
            if not succeeded:
                hint = (
                    "All model download sources failed.\n"
                    + "\n".join(f"  - {e}" for e in errors)
                    + "\nTips:\n"
                    "  * If you use a proxy, preserve env vars with: sudo -E microduck-asr-model "
                    + profile
                    + "\n"
                    "  * Or specify a custom mirror/URL: --mirror <BASE_URL> or --url <ARCHIVE_URL>\n"
                    "  * Or install offline from a local archive/dir: --from <PATH>"
                )
                raise SystemExit(hint)

        target.mkdir(exist_ok=True)
        for name in files:
            (work / name).replace(target / name)
    print(f"{profile}: installed {len(files)} verified files in {target}")


def main():
    models = json.loads(Path("@CMAKE_INSTALL_FULL_DATADIR@/microduck/asr-models.json").read_text(encoding="utf-8"))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=models, nargs="?")
    parser.add_argument("--directory", type=Path, default=Path("@ASR_MODELS_DIR@"))
    parser.add_argument("--mirror", help="Custom mirror base URL (overrides MICRODUCK_ASR_MIRROR and config)")
    parser.add_argument("--url", help="Direct archive URL (.tar.bz2 / .tar.gz) to download and verify")
    parser.add_argument("--from", dest="from_path", type=Path, help="Install from a local archive file or directory")
    parser.add_argument("--timeout", type=int, default=10, help="curl connect timeout in seconds (default: 10)")
    parser.add_argument("--no-mirror", action="store_true", help="Skip default domestic mirrors and use upstream URLs")
    args = parser.parse_args()
    if args.profile:
        install(
            args.profile,
            models[args.profile],
            args.directory,
            mirror=args.mirror,
            direct_url=args.url,
            from_path=args.from_path,
            timeout=args.timeout,
            no_mirror=args.no_mirror,
        )
    else:
        print("\n".join(models))


if __name__ == "__main__":
    main()
