#!/usr/bin/env python3
"""Reject a release tag that disagrees with CMake's generated version header or yuuka's package version."""
import json
import re
import sys
from pathlib import Path

tag, header = sys.argv[1:]
version = re.search(r'^#define JXRC_VERSION "([^"]+)"', Path(header).read_text(), re.M)[1]
compact_version = ''.join(version.split('.'))

package_json = Path(__file__).resolve().parent.parent / 'bindings' / 'yuuka' / 'package.json'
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
    print(f'Release version verified: {yuuka_version} (JXRConverter {version})')
else:
    expected = f'v{version}' + (f' or v{yuuka_version}' if yuuka_version else '')
    sys.exit(f'Release tag {tag!r} must match {expected}')
