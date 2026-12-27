#!/usr/bin/env bash
set -euo pipefail

root=$PWD
if [[ ! -f bindings/yuuka/wasm/dist/wasm32/jxrc.wasm ]]; then
  echo "Install the wasm32 runtime (docs/wasm.md) and rebuild Yuuka Wasm before packaging." >&2
  exit 1
fi
platform=$(node -p 'process.platform')
arch=$(node -p 'process.arch')
case "$platform" in
  linux) engine=libjxrc.so.0; raw_lib=libjxrc_raw.so.0 ;;
  darwin) engine=libjxrc.0.dylib; raw_lib=libjxrc_raw.0.dylib ;;
  win32) engine=jxrc.dll; raw_lib=jxrc_raw.dll ;;
  *) echo "Unsupported platform: $platform" >&2; exit 1 ;;
esac

# npm pack skips symlinks. Copy the real engine under the loader's ABI name.
stage=$(mktemp -d)
mkdir "$stage/package" "$stage/consumer" "$stage/wasm-out"
wasm_tgz=$(bash "$root/tools/pack_yuuka_wasm.sh" --out-dir "$stage/wasm-out")
cp -R bindings/yuuka/{dist,package.json,README.md} LICENSE COPYING COPYING.LESSER LICENSE.LGPL21 NOTICE THIRD_PARTY_LICENSE.md "$stage/package/"
extra_libs=("$engine")
if [[ -f "build/$raw_lib" ]]; then
  extra_libs+=("$raw_lib")
fi
cp -L build/jxrc_napi.node "${extra_libs[@]/#/build/}" "$stage/package/"
cd "$stage/package"
npm pkg set "os[0]=$platform" "cpu[0]=$arch"
if [[ "$platform" == linux ]]; then npm pkg set 'libc[0]=glibc'; fi
EXTRA_FILES="$(IFS=,; echo "${extra_libs[*]}")" node -e '
const fs = require("node:fs");
const pkg = JSON.parse(fs.readFileSync("package.json", "utf8"));
if (Array.isArray(pkg.files)) {
  const extras = ["jxrc_napi.node", ...process.env.EXTRA_FILES.split(",").filter(Boolean)];
  for (const f of extras) {
    if (!pkg.files.includes(f)) pkg.files.push(f);
  }
  fs.writeFileSync("package.json", JSON.stringify(pkg, null, 2) + "\n");
}
'
archive=$(npm pack --silent)
target="$root/build/${archive%.tgz}-$platform-$arch.tgz"
mv "$archive" "$target"

# Exercise both exports outside the checkout, without the build-tree fallback.
cd "$stage/consumer"
echo '{"private":true,"type":"module"}' > package.json
npm install --offline --no-audit --no-fund "$target" "$wasm_tgz"
cp "$root/bindings/yuuka/test.ts" .
YUUKA_EXPECT_BACKEND=native node test.ts
YUUKA_EXPECT_BACKEND=native bun test.ts
YUUKA_EXPECT_BACKEND=wasm node --no-addons test.ts
YUUKA_EXPECT_BACKEND=wasm JXRC_LIB_PATH=package.json node test.ts
