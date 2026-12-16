import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const require = createRequire(import.meta.url);
const __dirname = dirname(fileURLToPath(import.meta.url));
const repoRoot = resolve(__dirname, '..', '..');

function sharedLibName() {
  if (process.platform === 'win32') return 'jxrc.dll';
  if (process.platform === 'darwin') return 'libjxrc.0.dylib';
  return 'libjxrc.so.0';
}

function findFirstExisting(candidates, label) {
  for (const c of candidates) {
    if (c && existsSync(c)) return c;
  }
  throw new Error(`Cannot locate ${label}. Searched:\n${candidates.filter(Boolean).join('\n')}`);
}

const addonPath = findFirstExisting(
  [
    process.env.JXRC_ADDON_PATH,
    join(__dirname, 'jxrc_napi.node'),
    join(repoRoot, 'build', 'jxrc_napi.node'),
  ],
  'jxrc_napi.node'
);

const libName = sharedLibName();
const libPath = findFirstExisting(
  [
    process.env.JXRC_LIB_PATH,
    join(__dirname, libName),
    join(repoRoot, 'build', libName),
    process.platform === 'darwin' ? join(repoRoot, 'build', 'libjxrc.dylib') : null,
    process.platform === 'linux' ? join(repoRoot, 'build', 'libjxrc.so') : null,
  ],
  libName
);

const native = require(addonPath);
native.loadLibrary(libPath);

function assertUint8Array(input) {
  if (!(input instanceof Uint8Array)) {
    throw new TypeError('input must be a Buffer or Uint8Array');
  }
}

function withSignal(signal, fn) {
  if (!signal) return fn(null);
  if (signal.aborted) {
    const err = new Error('Operation cancelled');
    err.code = 'JXRC_ERR_CANCELLED';
    return Promise.reject(err);
  }
  const token = native.createCancelToken();
  const onAbort = () => native.cancelToken(token);
  signal.addEventListener('abort', onAbort, { once: true });
  return fn(token).finally(() => {
    signal.removeEventListener('abort', onAbort);
  });
}

export function getLibraryPath() {
  return libPath;
}

export function getAddonPath() {
  return addonPath;
}

export function version() {
  return native.version();
}

export function abiVersion() {
  return native.abiVersion();
}

export async function inspect(input) {
  assertUint8Array(input);
  const json = await native.inspectBytes(input);
  return JSON.parse(json);
}

export async function preview(input, { maxEdge = 384, signal } = {}) {
  assertUint8Array(input);
  return withSignal(signal, async (token) => {
    const res = await native.previewBytes(input, maxEdge, token);
    const meta = JSON.parse(res.metaJson);
    return {
      width: meta.width,
      height: meta.height,
      rgba: res.data,
      source: meta.source,
    };
  });
}

export async function convert(input, options = {}, { signal } = {}) {
  assertUint8Array(input);
  const optionsJson = options ? JSON.stringify(options) : null;
  return withSignal(signal, async (token) => {
    const res = await native.convertBytes(input, optionsJson, token);
    const meta = JSON.parse(res.metaJson);
    return {
      ...meta,
      data: res.data,
    };
  });
}

export class ConversionSession {
  #handle;

  constructor(handle) {
    this.#handle = handle;
  }

  static async create(input) {
    assertUint8Array(input);
    const handle = await native.sessionCreateBytes(input);
    return new ConversionSession(handle);
  }

  async convert(options = {}, { signal } = {}) {
    if (!this.#handle) throw new Error('ConversionSession is closed');
    const optionsJson = options ? JSON.stringify(options) : null;
    return withSignal(signal, async (token) => {
      const res = await native.sessionConvertBytes(this.#handle, optionsJson, token);
      const meta = JSON.parse(res.metaJson);
      return {
        ...meta,
        data: res.data,
      };
    });
  }

  async convertAnimation(options = {}, { signal } = {}) {
    if (!this.#handle) throw new Error('ConversionSession is closed');
    const optionsJson = options ? JSON.stringify(options) : null;
    return withSignal(signal, async (token) => {
      const res = await native.sessionConvertAnimationBytes(this.#handle, optionsJson, token);
      const meta = JSON.parse(res.metaJson);
      return {
        ...meta,
        data: res.data,
      };
    });
  }

  close() {
    if (this.#handle) {
      native.sessionDestroy(this.#handle);
      this.#handle = null;
    }
  }

  [Symbol.dispose]() {
    this.close();
  }
}
