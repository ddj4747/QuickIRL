#!/usr/bin/env python3

import os
import shutil
import sys
import subprocess
import re
from pathlib import Path

from relay.download_dependencies import install_dependencies

env_file_path = ".env"
default_env_content = """
# ==============================
# Project Environment Variables
# ==============================
#
# This file defines environment variables used by the build system
# (CMake, Conan, deployment tools, and platform-specific scripts).
#
# Fill in the values below and save this file.
#

# ------------------------------------------------
# DISABLE_DEBUG
# ------------------------------------------------
# Controls whether the Debug configuration is built.
#
# true / 1 / yes / on  -> Debug disabled
# false / 0 / no / off -> Debug enabled
#
# Example:
#   DISABLE_DEBUG=false
#
DISABLE_DEBUG=

# ------------------------------------------------
# BUILD_TESTS
# ------------------------------------------------
# Controls whether test targets are built.
#
# true / 1 / yes / on  -> Build tests
# false / 0 / no / off -> Skip tests
#
# Notes:
# - On Desktop: controls C++ test targets.
# - On Android: controls mobile test APK targets.
#
# Example:
#   BUILD_TESTS=true
#
BUILD_TESTS=true

# ------------------------------------------------
# QT_DIR
# ------------------------------------------------
# Full path to your Qt installation for desktop builds.
#
# Example (Windows, Qt 6.8.3, MSVC 2022 64-bit):
#   QT_DIR=C:\\Qt\\6.8.3\\msvc2022_64
#
# Example (Linux):
#   QT_DIR=/opt/Qt/6.8.3/gcc_64
#
QT_DIR=

# ------------------------------------------------
# OBS_STUDIO_PATH
# ------------------------------------------------
# Full path to your OBS Studio installation directory.
#
# Example (Windows):
#   OBS_STUDIO_PATH=C:\\Program Files\\obs-studio
#
# Example (Linux):
#   OBS_STUDIO_PATH=/usr/bin/obs
#
# Example (macOS):
#   OBS_STUDIO_PATH=/Applications/OBS.app
#
OBS_STUDIO_PATH=

"""


def pause():
    if os.environ.get("CI"):
        return
    input("Press Enter to continue...")


if not os.path.exists(env_file_path):
    with open(env_file_path, "w") as f:
        f.write(default_env_content)
    print(f"Fill env properties in: \"{env_file_path}\".")
    pause()
    sys.exit(-1)

# Load .env
with open(env_file_path, "r") as f:
    for line in f:
        line = line.strip()
        if line and not line.startswith("#"):
            key, _, value = line.partition("=")
            os.environ[key.strip()] = value.strip()


def check_env_var(name: str):
    if not os.environ.get(name):
        print(f"{name} is not set in \"{env_file_path}\"! Fill it before running this script.")
        pause()
        sys.exit(-1)


def _truthy(value: str | None) -> bool:
    return (value or "").strip().lower() in ("true", "1", "yes", "on")


def _detect_tool_version(executable: str, pattern: str) -> str | None:
    if not shutil.which(executable):
        return None
    try:
        out = subprocess.check_output([executable, "--version"], text=True, stderr=subprocess.STDOUT)
    except (OSError, subprocess.CalledProcessError):
        return None
    match = re.search(pattern, out)
    return match.group(1) if match else None


LOCAL_CONAN_PROFILE = Path("build") / "conan-quickirl.profile"


def write_local_conan_profile():
    """Writes a project-local profile so transitive tool_requires use the system cmake/ninja/pkg-config.

    It extends the user's default profile and is passed with -pr:a, so the global Conan home is never modified.
    """
    detected = []
    for executable, package, pattern in (
        ("cmake", "cmake", r"cmake version (\d+\.\d+\.\d+)"),
        ("ninja", "ninja", r"(\d+\.\d+\.\d+)"),
        ("pkg-config", "pkgconf", r"(\d+\.\d+\.\d+)"),
    ):
        version = _detect_tool_version(executable, pattern)
        if version:
            detected.append(f"{package}/{version}")

    LOCAL_CONAN_PROFILE.parent.mkdir(parents=True, exist_ok=True)
    text = "include(default)\n"
    if detected:
        text += "\n[platform_tool_requires]\n" + "\n".join(detected) + "\n"
    LOCAL_CONAN_PROFILE.write_text(text, encoding="utf-8")


check_env_var("DISABLE_DEBUG")
check_env_var("QT_DIR")
check_env_var("OBS_STUDIO_PATH")

build_relay = not (os.environ.get("BUILD_RELAY", "true").strip().lower() in ("false", "0", "no", "off"))
current_platform = sys.platform

if current_platform == "win32":
    cppstd = "20"
    extra_flags = ""
elif current_platform.startswith("linux"):
    cppstd = "gnu20"
    extra_flags = "-c tools.system.package_manager:mode=install -c tools.system.package_manager:sudo=True"
elif current_platform == "darwin":
    cppstd = "20"
    # Build dependencies for the plugin's minimum macOS (CMAKE_OSX_DEPLOYMENT_TARGET in CMakePresets.json).
    extra_flags = "-s os.version=13.3"
else:
    cppstd = "20"
    extra_flags = ""

required_packages = []
package_update_cmd = None
package_install_cmd = None

if current_platform.startswith("linux"):
    os_ids = set()

    try:
        with open("/etc/os-release", encoding="utf-8") as f:
            for line in f:
                line = line.strip()
                if not line or line.startswith("#") or "=" not in line:
                    continue
                key, _, value = line.partition("=")
                value = value.strip().strip("\"'")
                if key == "ID":
                    os_ids.add(value)
                elif key == "ID_LIKE":
                    os_ids.update(value.split())
    except OSError:
        pass

    if os_ids & {"fedora", "rhel", "centos"}:
        required_packages = [
            "gcc-c++",
            "cmake",
            "ninja-build",
            "pkgconf-pkg-config",
            "obs-studio",
            "obs-studio-devel",
            "qt6-qtbase-devel",
            "ffmpeg",
            "ffmpeg-devel",
            "libavcodec-freeworld",
            "simde-devel",
        ]
        package_install_cmd = ["sudo", "dnf", "install", "-y", "--allowerasing"]
    elif os_ids & {"debian", "ubuntu"}:
        required_packages = [
            "build-essential",
            "cmake",
            "ninja-build",
            "pkg-config",
            "obs-studio",
            "libobs-dev",
            "qt6-base-dev",
            "libavcodec-dev",
            "libavformat-dev",
            "libavutil-dev",
            "libswscale-dev",
            "libswresample-dev",
            "libsimde-dev",
        ]
        package_update_cmd = ["sudo", "apt-get", "update"]
        package_install_cmd = ["sudo", "apt-get", "install", "-y"]

common_build_missing = "--build=missing"

obs_dir = os.environ["OBS_STUDIO_PATH"]

if not os.path.exists(obs_dir):
    print(f"OBS_STUDIO_PATH points to a path that does not exist: \"{obs_dir}\"")
    pause()
    sys.exit(-1)


def install_required_packages():
    if not required_packages or _truthy(os.environ.get("CI")):
        return

    if package_update_cmd:
        print("Refreshing package lists...")
        result = subprocess.run(package_update_cmd)
        if result.returncode != 0:
            print(f"Failed to refresh package lists (exit {result.returncode})")
            pause()
            sys.exit(result.returncode)

    cmd = package_install_cmd + required_packages
    print(f"Installing required packages: {' '.join(required_packages)}")

    result = subprocess.run(cmd)
    if result.returncode != 0:
        print(f"Failed to install required packages (exit {result.returncode})")
        pause()
        sys.exit(result.returncode)


def run_conan_install(build_type: str, arch: str | None = None, output_folder: str | None = None):
    cmd_parts = [
        "conan",
        "install",
        ".",
        "-pr:a", str(LOCAL_CONAN_PROFILE),
        "-c", f'user.plugin:obs_location="{obs_dir}"',
        # Quoted: the command runs through a shell, where a bare & would background or split it.
        "-o", '"&:with_relay=%s"' % ("True" if build_relay else "False"),
        # Single-config layout on every platform: CMakePresets.json expects build/Release/generators.
        "-c", "tools.cmake.cmaketoolchain:generator=Ninja",
        common_build_missing,
        f"-s compiler.cppstd={cppstd}",
        f"-s build_type={build_type}"
    ]

    if arch:
        cmd_parts.append(f"-s arch={arch}")

    if output_folder:
        cmd_parts.extend(("-of", output_folder))
        cmd_parts.extend(("-c", "tools.cmake.cmaketoolchain:user_presets="))

    if current_platform == "win32":
        runtime_type = "Debug" if build_type == "Debug" else "Release"
        cmd_parts.append("-s compiler.runtime=dynamic")
        cmd_parts.append(f"-s compiler.runtime_type={runtime_type}")

    if extra_flags:
        cmd_parts.append(extra_flags)

    cmd = " ".join(cmd_parts)
    print(f"Running: {cmd}")

    result = subprocess.run(cmd, shell=True, env=os.environ)
    if result.returncode != 0:
        print(f"conan install failed for build_type={build_type} (exit {result.returncode})")
        sys.exit(result.returncode)


def conan_package_folder(generators_dir: Path, package_name: str, required: bool = True) -> Path | None:
    pattern = re.compile(rf'set\({re.escape(package_name)}_PACKAGE_FOLDER_RELEASE "([^"]+)"\)')
    for data_file in generators_dir.glob("*-data.cmake"):
        contents = data_file.read_text(encoding="utf-8")
        match = pattern.search(contents)
        if not match:
            continue

        folder = Path(match.group(1))
        if not folder.is_absolute():
            folder = (data_file.parent / folder).resolve()
        return folder

    if required:
        print(f"Could not locate the Conan package folder for {package_name} in {generators_dir}")
        sys.exit(-1)

    print(f"No Conan package folder for optional dependency {package_name}")
    return None


def lipo_static_libraries(package_name: str, arm_package: Path, x86_package: Path, universal_lib_dir: Path) -> list[
    str]:
    arm_lib_dir = arm_package / "lib"
    x86_lib_dir = x86_package / "lib"
    arm_libs = sorted(path for path in arm_lib_dir.glob("*.a") if path.is_file())
    if not arm_libs:
        print(f"No static libraries in {arm_lib_dir} for {package_name}")
        sys.exit(-1)

    x86_libs = {path.name: path for path in x86_lib_dir.glob("*.a") if path.is_file()}
    created: list[str] = []
    for arm_lib in arm_libs:
        x86_lib = x86_libs.get(arm_lib.name)
        if x86_lib is None:
            print(f"Missing x86_64 static library {arm_lib.name} for {package_name}")
            sys.exit(-1)

        output = universal_lib_dir / arm_lib.name
        result = subprocess.run(
            ["lipo", "-create", "-output", str(output), str(arm_lib), str(x86_lib)],
        )
        if result.returncode != 0:
            print(f"Failed to create universal {output} (exit {result.returncode})")
            sys.exit(result.returncode)

        created.append(arm_lib.name)
        print(f"Created universal {package_name} library {output}")

    return created


def create_macos_universal_libraries():
    arm_generators = Path("build/Release/generators")
    x86_generators = Path("build/Release-x86_64/build/Release/generators")
    universal_dir = Path(".deps/conan-macos-universal")
    universal_include_dir = universal_dir / "include"
    universal_lib_dir = universal_dir / "lib"

    shutil.rmtree(universal_dir, ignore_errors=True)
    universal_include_dir.mkdir(parents=True)
    universal_lib_dir.mkdir(parents=True)

    arm_miniupnpc = conan_package_folder(arm_generators, "miniupnpc")
    x86_miniupnpc = conan_package_folder(x86_generators, "miniupnpc")
    shutil.copytree(arm_miniupnpc / "include", universal_include_dir, dirs_exist_ok=True)
    lipo_static_libraries("miniupnpc", arm_miniupnpc, x86_miniupnpc, universal_lib_dir)

    arm_openssl = conan_package_folder(arm_generators, "openssl")
    x86_openssl = conan_package_folder(x86_generators, "openssl")
    openssl_libs = lipo_static_libraries("openssl", arm_openssl, x86_openssl, universal_lib_dir)
    missing_openssl = [name for name in ("libssl.a", "libcrypto.a") if name not in openssl_libs]
    if missing_openssl:
        print(f"OpenSSL package is missing required static libraries: {', '.join(missing_openssl)}")
        sys.exit(-1)

    arm_qr = conan_package_folder(arm_generators, "qr-code-generator")
    x86_qr = conan_package_folder(x86_generators, "qr-code-generator")
    lipo_static_libraries("qr-code-generator", arm_qr, x86_qr, universal_lib_dir)

    for optional_pkg in ("zlib", "yaml-cpp", "spdlog", "fmt"):
        arm_pkg = conan_package_folder(arm_generators, optional_pkg, required=False)
        if arm_pkg and any((arm_pkg / "lib").glob("*.a")):
            x86_pkg = conan_package_folder(x86_generators, optional_pkg)
            lipo_static_libraries(optional_pkg, arm_pkg, x86_pkg, universal_lib_dir)


if _truthy(os.environ.get("CLEAN_BUILD")):
    shutil.rmtree("build", ignore_errors=True)

print(f"Using OBS location: {obs_dir} (BUILD_RELAY={'true' if build_relay else 'false'})")

install_required_packages()
write_local_conan_profile()
install_dependencies(Path(".deps"), architecture="universal" if current_platform == "darwin" else None)
run_conan_install("Release")

if current_platform == "darwin":
    run_conan_install("Release", arch="x86_64", output_folder="build/Release-x86_64")
    create_macos_universal_libraries()

if not _truthy(os.environ.get("DISABLE_DEBUG")):
    run_conan_install("Debug")
