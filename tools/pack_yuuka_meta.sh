#!/usr/bin/env bash
set -euo pipefail

root=$PWD
version=""
out_dir="build/npm/meta"
verify=false

while [[ $# -gt 0 ]]; do
  case "$1" in
    --verify)
      verify=true
      shift
      ;;
    --version)
      version=${2:?Missing value for --version}
      shift 2
      ;;
    --out-dir)
      out_dir=${2:?Missing value for --out-dir}
      shift 2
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

for asset in wasm-worker.js wasm64/{index.mjs,index.d.ts,jxrc.mjs,jxrc.wasm,share/JXRConverter/licenses}; do
  if [[ ! -e "$root/bindings/yuuka/dist/$asset" ]]; then
    echo "Missing $asset. Install the wasm64 runtime (docs/wasm.md) and rebuild Yuuka." >&2
    exit 1
  fi
done

case "$out_dir" in
  /*|[A-Za-z]:/*) abs_out_dir=$out_dir ;;
  *) abs_out_dir="$root/$out_dir" ;;
esac

stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT

mkdir -p "$stage/package"
cp -R "$root/bindings/yuuka/dist" "$root/bindings/yuuka/package.json" "$root/bindings/yuuka/README.md" \
  "$root/LICENSE" "$root/COPYING" "$root/NOTICE" "$stage/package/"

commit=$(git -C "$root" rev-parse HEAD 2>/dev/null || echo "unknown")
cat > "$stage/package/SOURCE-ACCESS.txt" <<EOF
JXRConverter / yuuka-image $version source revision:
https://github.com/craftingmod/JXRConverter/tree/$commit

Native dependency repositories and pinned releases are listed in cmake/Dependencies.cmake.
See docs/redistribution.md and the included LICENSE, COPYING, and NOTICE files for
redistribution terms and third-party license obligations.
EOF

cd "$stage/package"

YUUKA_VERSION="$version" node -e '
const fs = require("node:fs");
const version = process.env.YUUKA_VERSION;

// 1. Update package.json
const pkg = JSON.parse(fs.readFileSync("package.json", "utf8"));
pkg.version = version;
pkg.optionalDependencies = {
  "@yuuka-image/linux-x64-gnu": version,
  "@yuuka-image/win32-x64": version,
  "@yuuka-image/darwin-arm64": version,
};
delete pkg.scripts;
delete pkg.devDependencies;
fs.writeFileSync("package.json", JSON.stringify(pkg, null, 2) + "\n");

// 2. Transform README.md for npmjs.com (keep JXRConverter SVG logo, strip relative character artwork & disclaimer)
let readme = fs.readFileSync("README.md", "utf8").replace(/\r\n/g, "\n");
readme = readme.replace(/<img[^>]*hayase_yuuka\.avif[^>]*>\n?/m, "");
readme = readme.replace(/^> \*Blue Archive\*[^\n]*\n\n?/m, "");
readme = readme.replace(/\n------\n<sub>[\s\S]*?<\/sub>\s*$/m, "\n");
readme = readme.replace(/\.\.\/\.\.\//g, "https://github.com/craftingmod/JXRConverter/blob/main/");
fs.writeFileSync("README.md", readme);
'

archive=$(npm pack --silent)
mkdir -p "$abs_out_dir"
mv "$archive" "$abs_out_dir/$archive"
echo "$abs_out_dir/$archive"

if [[ "$verify" == "true" ]]; then
  mkdir "$stage/consumer"
  cd "$stage/consumer"
  echo '{"private":true,"type":"module"}' > package.json
  npm install --offline --omit=optional --no-audit --no-fund "$abs_out_dir/$archive"
  cp "$root/bindings/yuuka/test.ts" .
  YUUKA_EXPECT_BACKEND=wasm node test.ts
  bun -e '
    import assert from "node:assert/strict"
    await assert.rejects(import("yuuka-image"), { code: "JXRC_NOT_LOADED", message: /Bun requires the native/ })
  '
  YUUKA_BACKEND=native node --input-type=module -e '
    import assert from "node:assert/strict"
    await assert.rejects(import("yuuka-image"), { code: "JXRC_NOT_LOADED" })
  '
fi
