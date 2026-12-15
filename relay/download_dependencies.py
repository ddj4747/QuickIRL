import argparse
import io
import os
import platform
import subprocess
import sys
import tarfile
import tempfile
import urllib.error
import urllib.request
import zipfile
from pathlib import Path


RELEASES = {
    "go-irl": ("ddj4747/go-irl", "v1.2.0"),
    # Upstream v1.22.1 (latest stable) plus QuickIRL's RTMP discovery patch, built by the fork's release workflow.
    "mediamtx": ("tapyk/mediamtx", "v1.22.1-quickirl.1"),
}

DOWNLOAD_TIMEOUT_SECONDS = 60


def download(url):
    with urllib.request.urlopen(url, timeout=DOWNLOAD_TIMEOUT_SECONDS) as response:
        return io.BytesIO(response.read())


def extract_binary_bytes(data, name, archive_name):
    if archive_name.endswith(".zip"):
        with zipfile.ZipFile(data) as archive:
            matches = [entry for entry in archive.namelist() if Path(entry).name == name]
            if len(matches) != 1:
                raise RuntimeError(f"Expected one {name} binary in archive")
            return archive.read(matches[0])
    with tarfile.open(fileobj=data, mode="r:gz") as archive:
        matches = [entry for entry in archive.getmembers() if entry.isfile() and Path(entry.name).name == name]
        if len(matches) != 1:
            raise RuntimeError(f"Expected one {name} binary in archive")
        with archive.extractfile(matches[0]) as binary:
            return binary.read()


def asset_for(name, version, system, arch):
    if name == "go-irl":
        go_system = "macos" if system == "darwin" else system
        go_arch = "x64" if arch == "amd64" else "arm64"
        return f"go-irl-{go_system}-{go_arch}.zip"
    extension = "zip" if system == "windows" else "tar.gz"
    return f"mediamtx_{version}_{system}_{arch}.{extension}"


def install_binary(data, name, destination, archive_name):
    content = extract_binary_bytes(data, name, archive_name)
    path = destination / name
    path.write_bytes(content)
    if not name.endswith(".exe"):
        path.chmod(0o755)
    print(f"Installed {name} to {path}")


def install_universal_macos_binary(name, repository, version, destination):
    with tempfile.TemporaryDirectory() as tmpdir:
        tmp = Path(tmpdir)
        slices = []
        installed_arches = []
        missing = []
        for arch in ("arm64", "amd64"):
            asset = asset_for(name, version, "darwin", arch)
            url = f"https://github.com/{repository}/releases/download/{version}/{asset}"
            try:
                data = download(url)
            except urllib.error.HTTPError as exc:
                if exc.code == 404:
                    missing.append(arch)
                    continue
                raise
            slice_path = tmp / f"{name}-{arch}"
            slice_path.write_bytes(extract_binary_bytes(data, name, asset))
            slices.append(str(slice_path))
            installed_arches.append(arch)

        if not slices:
            raise RuntimeError(f"No macOS release assets found for {name} {version}")

        output = destination / name
        if len(slices) > 1:
            subprocess.run(["lipo", "-create", "-output", str(output), *slices], check=True)
            print(f"Installed universal macOS {name} ({', '.join(installed_arches)}) to {output}")
        else:
            output.write_bytes(Path(slices[0]).read_bytes())
            print(f"Installed macOS {name} ({installed_arches[0]}) to {output}")
        output.chmod(0o755)

    if missing:
        message = (f"{repository} {version} publishes no macOS {', '.join(missing)} build of {name}; "
                   f"the universal package will only run {name} on {', '.join(installed_arches)} Macs")
        print(f"WARNING: {message}", file=sys.stderr)
        if os.environ.get("GITHUB_ACTIONS") == "true":
            print(f"::warning title={name} is not universal::{message}")

    return "universal" if not missing else installed_arches[0]


def install_dependencies(destination, target_platform=None, architecture=None):
    target_platform = target_platform or sys.platform
    raw_arch = (architecture or platform.machine()).lower()
    universal_macos = target_platform == "darwin" and raw_arch == "universal"
    arch = {"x86_64": "amd64", "amd64": "amd64", "aarch64": "arm64", "arm64": "arm64"}.get(raw_arch)
    if target_platform == "win32":
        system, arch = "windows", "amd64"
    elif target_platform == "darwin" and (universal_macos or arch):
        system = "darwin"
    elif target_platform.startswith("linux") and arch:
        system = "linux"
    else:
        raise ValueError(f"Unsupported platform or architecture: {target_platform}, {raw_arch}")

    destination = Path(destination)
    destination.mkdir(parents=True, exist_ok=True)
    requested_arch = "universal" if universal_macos else arch
    for name, (repository, version) in RELEASES.items():
        executable = name + (".exe" if system == "windows" else "")
        target_path = destination / executable
        stamp_path = destination / f".{name}.stamp"
        expected_stamp = f"{repository}@{version}:{system}:{requested_arch}"
        if target_path.is_file() and stamp_path.is_file() and stamp_path.read_text(encoding="utf-8").strip() == expected_stamp:
            print(f"Skipping {executable} (already installed: {expected_stamp})")
            continue

        installed_arch = requested_arch
        if universal_macos:
            installed_arch = install_universal_macos_binary(name, repository, version, destination)
        else:
            asset = asset_for(name, version, system, arch)
            url = f"https://github.com/{repository}/releases/download/{version}/{asset}"
            install_binary(download(url), executable, destination, asset)

        # Record what was really installed: a partial universal build is retried (and warned about) next run.
        stamp_path.write_text(f"{repository}@{version}:{system}:{installed_arch}\n", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("architecture", choices=("amd64", "arm64", "universal"))
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    target_platform = "darwin" if args.architecture == "universal" else "linux"
    install_dependencies(args.destination, target_platform=target_platform, architecture=args.architecture)


if __name__ == "__main__":
    main()
