import { createRequire } from "node:module";
import { existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { JxrcError, normalizeError } from "./errors.js";

export interface NativeBufferResult {
  metaJson: string;
  data: Buffer;
}

export interface NativeAddon {
  loadLibrary(libPath: string): void;
  version(): string;
  abiVersion(): number;
  createCancelToken(): unknown;
  cancelToken(token: unknown): void;
  inspectBytes(input: Uint8Array): Promise<string>;
  previewBytes(
    input: Uint8Array,
    maxEdge: number,
    token: unknown,
  ): Promise<NativeBufferResult>;
  convertBytes(
    input: Uint8Array,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>;
  convertFile(
    inputPath: string,
    outputPath: string,
    optionsJson: string | null,
  ): Promise<string>;
  sessionCreateBytes(input: Uint8Array): Promise<unknown>;
  sessionConvertBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>;
  sessionConvertAnimationBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<NativeBufferResult>;
  sessionDestroy(handle: unknown): void;
}

const require = createRequire(import.meta.url);
const __dirname = dirname(fileURLToPath(import.meta.url));
const pkgRoot = resolve(__dirname, "..");
const repoRoot = resolve(pkgRoot, "..", "..");

function sharedLibName(): string {
  if (process.platform === "win32") return "jxrc.dll";
  if (process.platform === "darwin") return "libjxrc.0.dylib";
  return "libjxrc.so.0";
}

function platformPackageName(): string | null {
  if (process.platform === "win32" && process.arch === "x64")
    return "@yuuka/win32-x64";
  if (process.platform === "darwin" && process.arch === "arm64")
    return "@yuuka/darwin-arm64";
  if (process.platform === "linux" && process.arch === "x64")
    return "@yuuka/linux-x64-gnu";
  return null;
}

function resolvePlatformPackageDir(): string | null {
  const pkgName = platformPackageName();
  if (!pkgName) return null;
  try {
    return dirname(require.resolve(`${pkgName}/package.json`));
  } catch {
    return null;
  }
}

function findFirstExisting(
  candidates: Array<string | null | undefined>,
  label: string,
): string {
  for (const c of candidates) {
    if (c && existsSync(c)) return c;
  }
  throw new JxrcError(
    "JXRC_NOT_LOADED",
    `Cannot locate ${label}. Searched:\n${candidates.filter(Boolean).join("\n")}`,
  );
}

const platformDir = resolvePlatformPackageDir();
const libName = sharedLibName();

const addonPath = findFirstExisting(
  [
    process.env.JXRC_ADDON_PATH,
    platformDir ? join(platformDir, "jxrc_napi.node") : null,
    join(pkgRoot, "jxrc_napi.node"),
    join(repoRoot, "build", "jxrc_napi.node"),
  ],
  "jxrc_napi.node",
);

const libPath = findFirstExisting(
  [
    process.env.JXRC_LIB_PATH,
    platformDir ? join(platformDir, libName) : null,
    join(pkgRoot, libName),
    join(repoRoot, "build", libName),
    process.platform === "darwin"
      ? join(repoRoot, "build", "libjxrc.dylib")
      : null,
    process.platform === "linux" ? join(repoRoot, "build", "libjxrc.so") : null,
  ],
  libName,
);

export const native = require(addonPath) as NativeAddon;
native.loadLibrary(libPath);

export function getLibraryPath(): string {
  return libPath;
}

export function getAddonPath(): string {
  return addonPath;
}

export function withAbortSignal<T>(
  signal: AbortSignal | undefined,
  fn: (token: unknown) => Promise<T>,
): Promise<T> {
  if (!signal) {
    return Promise.resolve()
      .then(() => fn(null))
      .catch((e: unknown) => {
        throw normalizeError(e);
      });
  }
  if (signal.aborted) {
    return Promise.reject(
      new JxrcError("JXRC_ERR_CANCELLED", "Operation cancelled"),
    );
  }
  const token = native.createCancelToken();
  const onAbort = () => native.cancelToken(token);
  signal.addEventListener("abort", onAbort, { once: true });
  return Promise.resolve()
    .then(() => fn(token))
    .catch((e: unknown) => {
      throw normalizeError(e);
    })
    .finally(() => {
      signal.removeEventListener("abort", onAbort);
    });
}
