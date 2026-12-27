import { readFileSync, writeFileSync } from "node:fs";
import { resolve } from "node:path";

const args = process.argv.slice(2);
const dryRun = args.includes("--dry-run");
const rawArg = args.find((arg) => !arg.startsWith("--"));

if (!rawArg) {
  console.error("Usage: bun run version:set <version> [--dry-run]");
  console.error("Examples:");
  console.error("  bun run version:set 0.1.2");
  console.error("  bun run version:set 0.1.2-jxr067");
  process.exit(1);
}

const repoRoot = resolve(import.meta.dir, "..", "..", "..");
const cmakePath = resolve(repoRoot, "CMakeLists.txt");
const cmakeText = readFileSync(cmakePath, "utf8");
const coreMatch = cmakeText.match(
  /project\(\s*JXRConverter\s+VERSION\s+([0-9]+(?:\.[0-9]+)*)/i,
);
if (!coreMatch) {
  console.error(`Failed to read JXRConverter VERSION from ${cmakePath}`);
  process.exit(1);
}

const coreVersion = coreMatch[1];
const compactCore = coreVersion.replaceAll(".", "");
const input = rawArg.trim().replace(/^v/i, "");

const suffixMatch = input.match(/^(.+)-jxr(\d+)$/i);
let baseVersion: string;
let yuukaVersion: string;

if (suffixMatch) {
  baseVersion = suffixMatch[1];
  const givenCore = suffixMatch[2];
  if (givenCore !== compactCore) {
    console.error(
      `Suffix -jxr${givenCore} does not match CMakeLists.txt version ${coreVersion} (expected -jxr${compactCore})`,
    );
    process.exit(1);
  }
  yuukaVersion = `${baseVersion}-jxr${compactCore}`;
} else {
  baseVersion = input;
  yuukaVersion = `${baseVersion}-jxr${compactCore}`;
}

if (!/^\d+(?:\.\d+)*(?:-[0-9A-Za-z.]+)?$/.test(baseVersion)) {
  console.error(`Invalid base version: ${baseVersion}`);
  process.exit(1);
}

function normalizePyVersion(ver: string): string {
  const pre = ver.match(
    /^(\d+(?:\.\d+)*)-(alpha|a|beta|b|rc|pre|preview|dev)(?:\.?(\d+))?$/i,
  );
  if (pre) {
    return ver;
  }
  const stripped = ver.match(/^(\d+(?:\.\d+)*)-.+$/);
  return stripped ? stripped[1] : ver;
}

const pyVersion = normalizePyVersion(baseVersion);

const jsonTargets = [
  "bindings/yuuka/package.json",
  "bindings/yuuka/wasm/package.json",
  "bindings/yuuka/core/package.json",
];

for (const relPath of jsonTargets) {
  const fullPath = resolve(repoRoot, relPath);
  const text = readFileSync(fullPath, "utf8");
  const updated = text.replace(
    /("version"\s*:\s*)"[^"]+"/,
    `$1"${yuukaVersion}"`,
  );
  if (updated === text && !text.includes(`"version": "${yuukaVersion}"`)) {
    console.error(`Could not find "version" field in ${relPath}`);
    process.exit(1);
  }
  if (!dryRun) {
    writeFileSync(fullPath, updated, "utf8");
  }
  console.log(`${dryRun ? "[dry-run] " : ""}${relPath} -> ${yuukaVersion}`);
}

const pyprojectRel = "bindings/python/pyproject.toml";
const pyprojectPath = resolve(repoRoot, pyprojectRel);
const pyprojectText = readFileSync(pyprojectPath, "utf8");
const pyprojectUpdated = pyprojectText.replace(
  /(\[project\][\s\S]*?^version\s*=\s*)"[^"]+"/m,
  `$1"${pyVersion}"`,
);
if (
  pyprojectUpdated === pyprojectText &&
  !pyprojectText.includes(`version = "${pyVersion}"`)
) {
  console.error(`Could not find [project].version in ${pyprojectRel}`);
  process.exit(1);
}
if (!dryRun) {
  writeFileSync(pyprojectPath, pyprojectUpdated, "utf8");
}
console.log(`${dryRun ? "[dry-run] " : ""}${pyprojectRel} -> ${pyVersion}`);
console.log(`Release tag: v${yuukaVersion} (JXRConverter ${coreVersion})`);
