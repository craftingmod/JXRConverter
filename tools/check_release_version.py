#!/usr/bin/env python3
"""Reject a release tag that disagrees with CMake's generated version header or yuuka's package version."""
import json
import re
import sys
import tomllib
from pathlib import Path


def normalize_base_version(ver: str) -> str:
    """Strip trailing non-prerelease hyphen suffixes (e.g. 0.1.1-jxr067 -> 0.1.1)."""
    m = re.fullmatch(
        r"(\d+(?:\.\d+)*)-(alpha|a|beta|b|rc|pre|preview|dev)(?:\.?(\d+))?",
        ver.strip(),
        re.IGNORECASE,
    )
    if m:
        return ver.strip()
    m_suffix = re.fullmatch(r"(\d+(?:\.\d+)*)-.+", ver.strip())
    return m_suffix.group(1) if m_suffix else ver.strip()


repo_root = Path(__file__).resolve().parent.parent
tag, header = sys.argv[1:]
version = re.search(r'^#define JXRC_VERSION "([^"]+)"', Path(header).read_text(), re.M)[1]
compact_version = ''.join(version.split('.'))

package_json = repo_root / 'bindings' / 'yuuka' / 'package.json'
yuuka_version = json.loads(package_json.read_text(encoding='utf-8'))['version'] if package_json.is_file() else None

if tag == f'v{version}':
    print(f'Release version verified: {version}')
elif yuuka_version and tag == f'v{yuuka_version}':
    suffix_match = re.search(r'-jxr(\d+)$', yuuka_version)
    if suffix_match and suffix_match.group(1) != compact_version:
        sys.exit(
            f'Yuuka package version {yuuka_version!r} (-jxr{suffix_match.group(1)}) '
            f'does not match CMake project version {version} (expected -jxr{compact_version})'
        )
    for rel_path in ('bindings/yuuka/wasm/package.json', 'bindings/yuuka/core/package.json'):
        sub_pkg = repo_root / rel_path
        if sub_pkg.is_file():
            sub_ver = json.loads(sub_pkg.read_text(encoding='utf-8'))['version']
            if sub_ver != yuuka_version:
                sys.exit(
                    f'{rel_path} version {sub_ver!r} does not match '
                    f'bindings/yuuka/package.json version {yuuka_version!r}'
                )
    pyproject = repo_root / 'bindings' / 'python' / 'pyproject.toml'
    if pyproject.is_file():
        py_ver = tomllib.loads(pyproject.read_text(encoding='utf-8'))['project']['version']
        expected_py_ver = normalize_base_version(yuuka_version)
        if py_ver != expected_py_ver:
            sys.exit(
                f'bindings/python/pyproject.toml version {py_ver!r} does not match '
                f'expected base version {expected_py_ver!r} (from {yuuka_version!r})'
            )
    print(f'Release version verified: {yuuka_version} (JXRConverter {version})')
else:
    expected = f'v{version}' + (f' or v{yuuka_version}' if yuuka_version else '')
    sys.exit(f'Release tag {tag!r} must match {expected}')
