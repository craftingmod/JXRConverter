#!/usr/bin/env python3
"""Assemble a self-contained PEP 427 wheel for the jxrc ctypes bindings."""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
import zipfile
from pathlib import Path

LICENSE_FILE_RE = re.compile(
    r"^(licen[cs]e|copying|copyright|patents|notice)([._-].*)?$",
    re.IGNORECASE,
)


def normalize_pep440_version(ver: str) -> str:
    """Convert common semver prerelease tags (e.g. 0.6.7-rc.1) to PEP 440,
    and strip unsupported trailing hyphen suffixes (e.g. 0.1.1-jxr067 -> 0.1.1).
    """
    ver = ver.strip()
    m = re.fullmatch(
        r"(\d+(?:\.\d+)*)-(alpha|a|beta|b|rc|pre|preview|dev)(?:\.?(\d+))?",
        ver,
        re.IGNORECASE,
    )
    if m:
        base, tag, num = m.group(1), m.group(2).lower(), m.group(3) or "0"
        if tag in ("alpha", "a"):
            return f"{base}a{num}"
        if tag in ("beta", "b"):
            return f"{base}b{num}"
        if tag in ("rc", "pre", "preview"):
            return f"{base}rc{num}"
        if tag == "dev":
            return f"{base}.dev{num}"
    m_suffix = re.fullmatch(r"(\d+(?:\.\d+)*)-.+", ver)
    if m_suffix:
        return m_suffix.group(1)
    return ver


def detect_platform() -> tuple[str, str, str]:
    """Return (engine_filename, raw_lib_filename, wheel_platform_tag) for the current host."""
    machine = platform.machine().lower()
    if sys.platform == "win32" and machine in ("amd64", "x86_64"):
        return "jxrc.dll", "jxrc_raw.dll", "win_amd64"
    if sys.platform == "linux" and machine in ("x86_64", "amd64"):
        return "libjxrc.so.0", "libjxrc_raw.so.0", "manylinux_2_36_x86_64"
    if sys.platform == "darwin" and machine in ("arm64", "aarch64"):
        return "libjxrc.0.dylib", "libjxrc_raw.0.dylib", "macosx_14_0_arm64"
    raise RuntimeError(f"Unsupported platform/architecture: {sys.platform}/{machine}")


def sha256_record(data: bytes) -> str:
    digest = hashlib.sha256(data).digest()
    encoded = base64.urlsafe_b64encode(digest).rstrip(b"=").decode("ascii")
    return f"sha256={encoded}"


def git_commit(repo_root: Path) -> str:
    try:
        res = subprocess.run(
            ["git", "-C", str(repo_root), "rev-parse", "HEAD"],
            check=True,
            capture_output=True,
            text=True,
        )
        return res.stdout.strip() or "unknown"
    except Exception:
        return "unknown"


def read_pyproject(pyproject_path: Path) -> dict:
    with pyproject_path.open("rb") as f:
        return tomllib.load(f)


def read_yuuka_version(repo_root: Path) -> str | None:
    package_json = repo_root / "bindings" / "yuuka" / "package.json"
    if not package_json.is_file():
        return None
    data = json.loads(package_json.read_text(encoding="utf-8"))
    ver = data.get("version")
    return str(ver) if ver else None


def build_wheel(
    repo_root: Path,
    build_dir: Path,
    out_dir: Path,
    version: str | None,
    platform_tag: str | None,
) -> Path:
    py_root = repo_root / "bindings" / "python"
    src_root = py_root / "src"
    pkg_src = src_root / "yuuka"
    module_name = pkg_src.name
    native_arc_dir = f"{module_name}/jxrc"
    pyproject = read_pyproject(py_root / "pyproject.toml")
    project = pyproject["project"]

    pkg_name = str(project["name"])
    raw_version = version or read_yuuka_version(repo_root) or str(project["version"])
    pkg_version = normalize_pep440_version(raw_version)
    summary = str(project.get("description", ""))
    requires_python = str(project.get("requires-python", ">=3.11"))
    license_field = project.get("license", {})
    license_text = (
        license_field.get("text", "GPL-3.0-or-later")
        if isinstance(license_field, dict)
        else str(license_field)
    )

    engine_name, raw_lib_name, detected_tag = detect_platform()
    wheel_tag = platform_tag or detected_tag

    engine_path = (build_dir / engine_name).resolve()
    if not engine_path.is_file():
        raise FileNotFoundError(
            f"Missing native engine library: {engine_path}"
        )
    raw_lib_path = (build_dir / raw_lib_name).resolve()

    out_dir.mkdir(parents=True, exist_ok=True)
    wheel_filename = f"{pkg_name}-{pkg_version}-py3-none-{wheel_tag}.whl"
    wheel_path = out_dir / wheel_filename
    dist_info = f"{pkg_name}-{pkg_version}.dist-info"

    readme_path = py_root / "README.md"
    readme_body = readme_path.read_text(encoding="utf-8") if readme_path.is_file() else ""

    metadata_lines = [
        "Metadata-Version: 2.1",
        f"Name: {pkg_name}",
        f"Version: {pkg_version}",
        f"Summary: {summary}",
        f"Requires-Python: {requires_python}",
        f"License: {license_text}",
    ]

    keywords = project.get("keywords")
    if isinstance(keywords, list) and keywords:
        metadata_lines.append(f"Keywords: {','.join(str(k) for k in keywords)}")

    for classifier in project.get("classifiers", []):
        metadata_lines.append(f"Classifier: {classifier}")

    urls = project.get("urls", {})
    if isinstance(urls, dict):
        for label, url in urls.items():
            metadata_lines.append(f"Project-URL: {label}, {url}")

    metadata_lines.append("Description-Content-Type: text/markdown")
    metadata_text = "\n".join(metadata_lines) + "\n\n" + readme_body

    wheel_text = (
        "Wheel-Version: 1.0\n"
        "Generator: pack_python_wheel.py\n"
        "Root-Is-Purelib: false\n"
        f"Tag: py3-none-{wheel_tag}\n"
    )

    commit = git_commit(repo_root)
    source_access = (
        f"JXRConverter / {pkg_name} {pkg_version} ({wheel_tag}) source revision:\n"
        f"https://github.com/craftingmod/JXRConverter/tree/{commit}\n\n"
        "Native dependency repositories and pinned releases are listed in cmake/Dependencies.cmake.\n"
        "See docs/redistribution.md and the included LICENSE, COPYING, NOTICE, and licenses/third_party/\n"
        "files for redistribution terms and third-party license obligations.\n"
    )

    records: list[tuple[str, str, int]] = []

    def write_bytes(zf: zipfile.ZipFile, arcname: str, data: bytes) -> None:
        info = zipfile.ZipInfo(arcname)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        zf.writestr(info, data)
        records.append((arcname, sha256_record(data), len(data)))

    with zipfile.ZipFile(wheel_path, mode="w", compression=zipfile.ZIP_DEFLATED) as zf:
        # 1. Pure Python package modules
        for path in sorted(pkg_src.rglob("*.py")):
            if "__pycache__" in path.parts:
                continue
            rel = path.relative_to(pkg_src).as_posix()
            write_bytes(zf, f"{module_name}/{rel}", path.read_bytes())

        # 2. Bundled native engine library (and optional shared LibRaw) beside yuuka/jxrc/__init__.py
        for lib_name, lib_path in ((engine_name, engine_path), (raw_lib_name, raw_lib_path)):
            if not lib_path.is_file():
                continue
            lib_bytes = lib_path.read_bytes()
            info = zipfile.ZipInfo(f"{native_arc_dir}/{lib_name}")
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (0o644 if sys.platform == "win32" else 0o755) << 16
            zf.writestr(info, lib_bytes)
            records.append(
                (f"{native_arc_dir}/{lib_name}", sha256_record(lib_bytes), len(lib_bytes))
            )

        # 3. dist-info metadata
        write_bytes(zf, f"{dist_info}/METADATA", metadata_text.encode("utf-8"))
        write_bytes(zf, f"{dist_info}/WHEEL", wheel_text.encode("utf-8"))

        # 4. Licenses & source access notice
        for license_name in ("LICENSE", "COPYING", "COPYING.LESSER", "LICENSE.LGPL21", "NOTICE", "THIRD_PARTY_LICENSE.md"):
            src = repo_root / license_name
            if src.is_file():
                write_bytes(
                    zf,
                    f"{dist_info}/licenses/{license_name}",
                    src.read_bytes(),
                )

        write_bytes(
            zf,
            f"{dist_info}/licenses/SOURCE-ACCESS.txt",
            source_access.encode("utf-8"),
        )

        deps_dir = build_dir / "_deps"
        if deps_dir.is_dir():
            for entry in sorted(deps_dir.iterdir()):
                if not entry.is_dir() or not entry.name.endswith("-src"):
                    continue
                dep_name = entry.name[:-4]
                for file_path in sorted(entry.rglob("*")):
                    if ".git" in file_path.parts or not LICENSE_FILE_RE.match(
                        file_path.name
                    ):
                        continue
                    try:
                        if not file_path.is_file():
                            continue
                    except OSError:
                        continue
                    rel = file_path.relative_to(entry).as_posix()
                    write_bytes(
                        zf,
                        f"{dist_info}/licenses/third_party/{dep_name}/{rel}",
                        file_path.read_bytes(),
                    )

        # 5. RECORD (must be last)
        record_lines = [
            f"{arcname},{digest},{size}" for arcname, digest, size in records
        ]
        record_lines.append(f"{dist_info}/RECORD,,")
        record_data = ("\n".join(record_lines) + "\n").encode("utf-8")
        zf.writestr(f"{dist_info}/RECORD", record_data)

    return wheel_path


def verify_wheel(repo_root: Path, wheel_path: Path) -> None:
    """Install the wheel into an isolated temporary venv and run unit tests."""
    with tempfile.TemporaryDirectory(prefix="jxrc-wheel-verify-") as tmp:
        tmp_path = Path(tmp).resolve()
        venv_dir = tmp_path / "venv"
        uv_exe = shutil.which("uv")

        if uv_exe:
            subprocess.run(
                [uv_exe, "venv", str(venv_dir), "--python", sys.executable],
                check=True,
            )
            venv_python = (
                venv_dir / "Scripts" / "python.exe"
                if sys.platform == "win32"
                else venv_dir / "bin" / "python"
            )
            subprocess.run(
                [
                    uv_exe,
                    "pip",
                    "install",
                    "--python",
                    str(venv_python),
                    "--offline",
                    "--no-deps",
                    str(wheel_path),
                ],
                check=True,
            )
        else:
            subprocess.run([sys.executable, "-m", "venv", str(venv_dir)], check=True)
            venv_python = (
                venv_dir / "Scripts" / "python.exe"
                if sys.platform == "win32"
                else venv_dir / "bin" / "python"
            )
            has_pip = (
                subprocess.run(
                    [str(venv_python), "-m", "pip", "--version"],
                    stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL,
                ).returncode
                == 0
            )
            if has_pip:
                subprocess.run(
                    [
                        str(venv_python),
                        "-m",
                        "pip",
                        "install",
                        "--no-index",
                        "--no-deps",
                        str(wheel_path),
                    ],
                    check=True,
                )
            else:
                site_packages_out = subprocess.run(
                    [
                        str(venv_python),
                        "-c",
                        "import sysconfig; print(sysconfig.get_paths()['platlib'])",
                    ],
                    check=True,
                    capture_output=True,
                    text=True,
                ).stdout.strip()
                target_dir = Path(site_packages_out)
                target_dir.mkdir(parents=True, exist_ok=True)
                with zipfile.ZipFile(wheel_path, "r") as zf:
                    record_names = [
                        n for n in zf.namelist() if n.endswith(".dist-info/RECORD")
                    ]
                    if len(record_names) != 1:
                        raise RuntimeError(
                            f"Expected 1 RECORD file in wheel, found {len(record_names)}"
                        )
                    record_text = zf.read(record_names[0]).decode("utf-8")
                    for line in record_text.splitlines():
                        if not line.strip():
                            continue
                        arcname, digest, size_str = line.split(",", 2)
                        if arcname == record_names[0]:
                            continue
                        data = zf.read(arcname)
                        if digest and sha256_record(data) != digest:
                            raise RuntimeError(f"RECORD hash mismatch for {arcname}")
                        if size_str and len(data) != int(size_str):
                            raise RuntimeError(f"RECORD size mismatch for {arcname}")
                    zf.extractall(target_dir)

        clean_env = os.environ.copy()
        clean_env.pop("PYTHONPATH", None)
        clean_env.pop("JXRC_LIBRARY_PATH", None)

        check_script = (
            "from pathlib import Path; "
            "import yuuka; "
            "from yuuka import jxrc; "
            f"root = Path({str(tmp_path)!r}).resolve(); "
            "yuuka_path = Path(yuuka.__file__).resolve(); "
            "mod_path = Path(jxrc.__file__).resolve(); "
            "assert yuuka_path.is_relative_to(root), f'Imported yuuka outside venv: {yuuka_path}'; "
            "assert mod_path.is_relative_to(root), f'Imported yuuka.jxrc outside venv: {mod_path}'; "
            "lib = jxrc.load_library(); "
            "lib_path = Path(lib._name).resolve(); "
            "assert lib_path.is_relative_to(root), f'Loaded native lib outside venv: {lib_path}'; "
            "print(f'Verified yuuka import: {yuuka_path}'); "
            "print(f'Verified jxrc import:  {mod_path}'); "
            "print(f'Verified bundled lib:  {lib_path}')"
        )
        subprocess.run(
            [str(venv_python), "-c", check_script],
            check=True,
            env=clean_env,
        )

        tests_dir = repo_root / "bindings" / "python" / "tests"
        subprocess.run(
            [
                str(venv_python),
                "-m",
                "unittest",
                "discover",
                "-s",
                str(tests_dir),
                "-v",
            ],
            check=True,
            env=clean_env,
        )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", default=None, help="Override package version")
    parser.add_argument("--build-dir", default="build", help="CMake build directory")
    parser.add_argument(
        "--out-dir",
        default="build/python/dist",
        help="Output directory for generated wheel",
    )
    parser.add_argument(
        "--platform-tag",
        default=None,
        help="Override wheel platform tag (e.g. win_amd64, manylinux_2_36_x86_64)",
    )
    parser.add_argument(
        "--verify",
        action="store_true",
        help="Install wheel into a temporary venv and run unit tests",
    )
    args = parser.parse_args()

    repo_root = Path.cwd().resolve()
    build_dir = Path(args.build_dir).resolve()
    out_dir = Path(args.out_dir).resolve()

    wheel_path = build_wheel(
        repo_root=repo_root,
        build_dir=build_dir,
        out_dir=out_dir,
        version=args.version,
        platform_tag=args.platform_tag,
    )
    print(wheel_path)

    if args.verify:
        verify_wheel(repo_root, wheel_path)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
