#!/usr/bin/env bash
set -euo pipefail

root=$PWD
version=""
out_dir="build/npm/platforms"
verify=false

while [[ $# -gt 0 ]]; do
  case "$1" in
    --version)
      version=${2:?Missing value for --version}
      shift 2
      ;;
    --out-dir)
      out_dir=${2:?Missing value for --out-dir}
      shift 2
      ;;
    --verify)
      verify=true
      shift
      ;;
    *)
      echo "Unknown option: $1" >&2
      exit 1
      ;;
  esac
done

if [[ -z "$version" ]]; then
  version=$(node -p 'JSON.parse(require("fs").readFileSync("bindings/yuuka/package.json", "utf8")).version')
fi

platform=$(node -p 'process.platform')
arch=$(node -p 'process.arch')
libc=""

case "$platform-$arch" in
  linux-x64)
    suffix="linux-x64-gnu"
    engine="libjxrc.so.0"
    raw_lib="libjxrc_raw.so.0"
    libc="glibc"
    ;;
  win32-x64)
    suffix="win32-x64"
    engine="jxrc.dll"
    raw_lib="jxrc_raw.dll"
    ;;
  darwin-arm64)
    suffix="darwin-arm64"
    engine="libjxrc.0.dylib"
    raw_lib="libjxrc_raw.0.dylib"
    ;;
  *)
    echo "Unsupported platform/arch: $platform/$arch" >&2
    exit 1
    ;;
esac

if [[ ! -f "$root/build/jxrc_napi.node" || ! -f "$root/build/$engine" || ! -f "$root/build/$raw_lib" ]]; then
  echo "Missing native build outputs in build/ (expected jxrc_napi.node, $engine, and $raw_lib)." >&2
  exit 1
fi

case "$out_dir" in
  /*|[A-Za-z]:/*) abs_out_dir=$out_dir ;;
  *) abs_out_dir="$root/$out_dir" ;;
esac

# Resolve native OS path to build/_deps before leaving $root (avoids MSYS path issues in Node).
deps_dir=$(node -p 'require("node:path").resolve("build/_deps")')

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

mkdir -p "$stage/package" "$stage/consumer" "$stage/meta-out"

# npm pack skips symlinks. Copy the real engine and raw codec library under the loader's ABI names.
cp -L "$root/build/jxrc_napi.node" "$root/build/$engine" "$root/build/$raw_lib" "$stage/package/"
cp "$root/LICENSE" "$root/COPYING" "$root/NOTICE" "$stage/package/"

commit=$(git -C "$root" rev-parse HEAD 2>/dev/null || echo "unknown")
cat > "$stage/package/SOURCE-ACCESS.txt" <<EOF
JXRConverter / @yuuka-image/$suffix $version source revision:
https://github.com/craftingmod/JXRConverter/tree/$commit

Native dependency repositories and pinned releases are listed in cmake/Dependencies.cmake.
See docs/redistribution.md and the included LICENSE, COPYING, NOTICE, and licenses/
files for redistribution terms and third-party license obligations.
EOF

cd "$stage/package"

DEPS_DIR="$deps_dir" \
PKG_SUFFIX="$suffix" \
PKG_VERSION="$version" \
PKG_OS="$platform" \
PKG_CPU="$arch" \
PKG_LIBC="$libc" \
PKG_ENGINE="$engine" \
PKG_RAW_LIB="$raw_lib" \
node -e '
const fs = require("node:fs");
const path = require("node:path");

const depsDir = process.env.DEPS_DIR;
const suffix = process.env.PKG_SUFFIX;
const version = process.env.PKG_VERSION;
const os = process.env.PKG_OS;
const cpu = process.env.PKG_CPU;
const libc = process.env.PKG_LIBC;
const engine = process.env.PKG_ENGINE;
const rawLib = process.env.PKG_RAW_LIB;

// 1. Collect third-party dependency license files from build/_deps/*-src
const licensePattern = /^(licen[cs]e|copying|copyright|patents|notice)([._-].*)?$/i;
const licensesOut = path.resolve("licenses");
fs.mkdirSync(licensesOut, { recursive: true });

function walkLicenses(dir, baseDir, destRoot) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (entry.name === ".git") continue;
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      walkLicenses(full, baseDir, destRoot);
    } else if (entry.isFile() && licensePattern.test(entry.name)) {
      const rel = path.relative(baseDir, full);
      const target = path.join(destRoot, rel);
      fs.mkdirSync(path.dirname(target), { recursive: true });
      fs.copyFileSync(full, target);
    }
  }
}

if (fs.existsSync(depsDir)) {
  for (const entry of fs.readdirSync(depsDir, { withFileTypes: true })) {
    if (!entry.isDirectory() || !entry.name.endsWith("-src")) continue;
    const depName = entry.name.slice(0, -4);
    const srcDir = path.join(depsDir, entry.name);
    walkLicenses(srcDir, srcDir, path.join(licensesOut, depName));
  }
}

// 2. Write platform package.json
const pkg = {
  name: `@yuuka-image/${suffix}`,
  version,
  description: `Prebuilt native JXRConverter engine and Node-API addon for yuuka-image (${suffix})`,
  license: "GPL-3.0-or-later",
  os: [os],
  cpu: [cpu],
  ...(libc ? { libc: [libc] } : {}),
  preferUnplugged: true,
  files: [
    "jxrc_napi.node",
    engine,
    rawLib,
    "LICENSE",
    "COPYING",
    "NOTICE",
    "SOURCE-ACCESS.txt",
    "licenses",
  ],
  repository: {
    type: "git",
    url: "git+https://github.com/craftingmod/JXRConverter.git",
    directory: "bindings/yuuka",
  },
  homepage: "https://github.com/craftingmod/JXRConverter/tree/main/bindings/yuuka#readme",
  bugs: {
    url: "https://github.com/craftingmod/JXRConverter/issues",
  },
  publishConfig: {
    access: "public",
  },
};

fs.writeFileSync("package.json", JSON.stringify(pkg, null, 2) + "\n");
'

archive=$(npm pack --silent)
mkdir -p "$abs_out_dir"
target="$abs_out_dir/$archive"
mv "$archive" "$target"
echo "$target"

if [[ "$verify" == "true" ]]; then
  cd "$root"
  meta_tgz=$(bash "$root/tools/pack_yuuka_meta.sh" --version "$version" --out-dir "$stage/meta-out")
  cd "$stage/consumer"
  echo '{"private":true,"type":"module"}' > package.json
  npm install --offline --no-audit --no-fund "$target" "$meta_tgz"
  cp "$root/bindings/yuuka/test.ts" .
  YUUKA_EXPECT_BACKEND=native node test.ts
  YUUKA_EXPECT_BACKEND=native bun test.ts
fi
