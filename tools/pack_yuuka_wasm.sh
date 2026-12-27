#!/usr/bin/env bash
set -euo pipefail

root=$PWD
version=""
out_dir="build/npm/wasm"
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
  version=$(node -p 'JSON.parse(require("fs").readFileSync("bindings/yuuka/wasm/package.json", "utf8")).version')
fi

for asset in cli.js web.js vite.js bun.js wasm32/{index.mjs,index.d.ts,worker.mjs,jxrc.mjs,jxrc.wasm,jxrc_raw.mjs,jxrc_raw.wasm,share/JXRConverter/licenses}; do
  if [[ ! -e "$root/bindings/yuuka/wasm/dist/$asset" ]]; then
    echo "Missing $asset in bindings/yuuka/wasm/dist. Install the wasm32 runtime (docs/wasm.md) and rebuild." >&2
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
cp -R "$root/bindings/yuuka/wasm/dist" "$root/bindings/yuuka/wasm/package.json" "$root/bindings/yuuka/wasm/README.md" \
  "$root/LICENSE" "$root/COPYING" "$root/COPYING.LESSER" "$root/LICENSE.LGPL21" "$root/NOTICE" "$root/THIRD_PARTY_LICENSE.md" "$stage/package/"

commit=$(git -C "$root" rev-parse HEAD 2>/dev/null || echo "unknown")
cat > "$stage/package/SOURCE-ACCESS.txt" <<EOF
JXRConverter / @yuuka-image/wasm $version source revision:
https://github.com/craftingmod/JXRConverter/tree/$commit

Native dependency repositories and pinned releases are listed in cmake/Dependencies.cmake.
See docs/redistribution.md and the included LICENSE, COPYING, and NOTICE files for
redistribution terms and third-party license obligations.
EOF

cd "$stage/package"

YUUKA_VERSION="$version" node -e '
const fs = require("node:fs");
const pkg = JSON.parse(fs.readFileSync("package.json", "utf8"));
pkg.version = process.env.YUUKA_VERSION;
delete pkg.scripts;
delete pkg.devDependencies;
fs.writeFileSync("package.json", JSON.stringify(pkg, null, 2) + "\n");

let readme = fs.readFileSync("README.md", "utf8").replace(/\r\n/g, "\n");
readme = readme.replace(/\.\.\/\.\.\/\.\.\//g, "https://github.com/craftingmod/JXRConverter/blob/main/");
readme = readme.replace(/\.\.\/README\.md/g, "https://github.com/craftingmod/JXRConverter/blob/main/bindings/yuuka/README.md");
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
  npm install --offline --no-audit --no-fund "$abs_out_dir/$archive"
  cat > verify.mjs <<'EOF'
import assert from "node:assert/strict"
import { createConverter } from "@yuuka-image/wasm"
import { jxrcPlugin } from "@yuuka-image/wasm/vite"
import { createJxrcHandler } from "@yuuka-image/wasm/bun"
import { createWebConverter } from "@yuuka-image/wasm/web"

assert.equal(typeof createConverter, "function")
assert.equal(typeof createWebConverter, "function")
assert.equal(jxrcPlugin().name, "yuuka-image-jxrc")
assert.equal(createJxrcHandler().coep, "credentialless")

const converter = await createConverter()
try {
  assert.equal(converter.abiVersion, 1)
} finally {
  converter.close()
}
EOF
  node verify.mjs
  ./node_modules/.bin/jxrconvert --version
fi
