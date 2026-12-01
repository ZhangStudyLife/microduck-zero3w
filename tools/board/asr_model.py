#!/usr/bin/python3
"""Install one optional ASR profile from the upstream sherpa-onnx release."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def install(profile, spec, directory):
    target = directory / profile
    files = spec["files"]
    if all((target / name).is_file() and digest(target / name) == sha for name, (_, sha) in files.items()):
        print(f"{profile}: verified {len(files)} installed files")
        return
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=directory) as work:
        work = Path(work)
        archive = spec["archive"]
        url = "https://github.com/k2-fsa/sherpa-onnx/releases/download/asr-models/" + archive
        subprocess.run(["curl", "--fail", "--location", "--retry", "2", "--output", work / archive, url], check=True)
        members = {archive.removesuffix(".tar.bz2") + "/" + src: name for name, (src, _) in files.items()}
        with tarfile.open(work / archive, "r|bz2") as bundle:
            for member in bundle:
                if member.name in members and member.isfile():
                    path = work / members.pop(member.name)
                    with bundle.extractfile(member) as source, path.open("wb") as dest:
                        shutil.copyfileobj(source, dest)
                    if digest(path) != files[path.name][1]:
                        raise SystemExit(f"SHA-256 mismatch: {path.name}")
                    path.chmod(0o644)
        if members:
            raise SystemExit("Missing archive members: " + ", ".join(members))
        target.mkdir(exist_ok=True)
        for name in files:
            (work / name).replace(target / name)
    print(f"{profile}: installed {len(files)} verified files in {target}")


def main():
    models = json.loads(Path("@CMAKE_INSTALL_FULL_DATADIR@/microduck/asr-models.json").read_text())
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", choices=models, nargs="?")
    parser.add_argument("--directory", type=Path, default=Path("@ASR_MODELS_DIR@"))
    args = parser.parse_args()
    if args.profile:
        install(args.profile, models[args.profile], args.directory)
    else:
        print("\n".join(models))


if __name__ == "__main__":
    main()
