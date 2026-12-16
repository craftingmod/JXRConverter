import { createRequire } from 'node:module';
import { existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

export type Mode = 'preserve' | 'process';

export type Target =
  | 'jpeg'
  | 'jpeg-gainmap'
  | 'jxl'
  | 'jxl-linear'
  | 'jxl-scrgb'
  | 'jxl-pq'
  | 'jxl-hlg'
  | 'jxl-gainmap'
  | 'avif'
  | 'avif-pq'
  | 'avif-hlg'
  | 'avif-gainmap'
  | 'png'
  | 'png-hdr'
  | 'png-pq'
  | 'png-hlg'
  | 'webp';

export type Preset = 'lossless' | 'high' | 'medium' | 'low' | 'custom';
export type AvifChroma = 'auto' | '444' | '420' | '422';
export type ExportColorSpace = 'auto' | 'preserve' | 'srgb' | 'display-p3' | 'bt2020';
export type TransparencyBackground = 'white' | 'black' | 'white-remove-alpha' | 'black-remove-alpha';
export type GainMapReconstruction = 'off' | 'auto' | 'full';
export type SdrToneMapper =
  | 'reinhard'
  | 'extended-reinhard'
  | 'logarithmic'
  | 'skiv'
  | 'skiv-custom'
  | 'skiv-manual'
  | 'mpcvr';
export type SdrColorMapping = 'max-rgb' | 'luminance' | 'per-channel' | 'ictcp';

export interface RawControls {
  hdrMode?: 'source' | 'boost' | 'custom';
  exposure?: number;
  whiteBalance?:
    | 'camera'
    | 'auto'
    | 'daylight'
    | 'cloudy'
    | 'shade'
    | 'tungsten'
    | 'fluorescent'
    | 'flash'
    | 'kelvin'
    | number;
  kelvin?: number;
  highlightStops?: number;
  shoulder?: number;
  targetNits?: number;
  shadows?: number;
  midtones?: number;
  highlights?: number;
  cameraLook?: boolean;
  linearHdr?: boolean;
  autoExposure?: boolean;
  autoExposureProtectHighlights?: boolean;
}

export interface GainMapOptions {
  scale?: number;
  distance?: number;
  quality?: number;
  depth?: 8 | 10 | 12;
  channels?: 'auto' | 'rgb' | 'mono';
  jxlMode?: 'auto' | 'modular' | 'xyb-vardct' | 'non-xyb-vardct';
}

export interface ConvertOptions {
  mode?: Mode;
  target?: Target;
  preset?: Preset;
  quality?: number;
  jxlDistance?: number;
  jxlEffort?: number;
  avifDepth?: 8 | 10 | 12;
  avifSpeed?: number;
  avifChroma?: AvifChroma;
  pngDepth?: 8 | 16;
  autoBitDepth?: boolean;
  downsizeGainmap?: boolean;
  raw?: RawControls;
  gainMap?: GainMapOptions;
  exposure?: number;
  sdrToneMap?: boolean;
  sdrToneMapper?: SdrToneMapper;
  sdrColorMapping?: SdrColorMapping;
  sdrShadows?: number;
  sdrMidtones?: number;
  sdrHighlights?: number;
  sdrShoulder?: number;
  sdrHdrRangeNits?: number;
  sdrAutoToneCurve?: boolean;
  sdrAutoHdrRange?: boolean;
  exportColorSpace?: ExportColorSpace;
  maxEdge?: number;
  threads?: number;
  jpegTranscoding?: boolean;
  transparencyBackground?: TransparencyBackground;
  keepExif?: boolean;
  srgbClamp?: boolean;
  extendedBt2020?: boolean;
  convertGamut?: boolean;
  gainMapReconstruction?: GainMapReconstruction;
}

export interface ImageInfo {
  width: number;
  height: number;
  bits: number;
  raw: boolean;
  gainmap: boolean;
  hdr: boolean;
  wideGamut: boolean;
  format: string;
  transfer: string;
  primaries: string;
  animated: boolean;
  sourcePrimaries: 'unspecified' | 'bt709' | 'display-p3' | 'bt2020' | 'custom';
  extendedRgb: boolean;
  scrgb: boolean;
}

export interface PreviewResult {
  width: number;
  height: number;
  rgba: Buffer;
  source: ImageInfo;
}

export interface ConvertResult {
  width: number;
  height: number;
  gainmap: boolean;
  transfer: number;
  encoding: string;
  skipped: boolean;
  colorFallback: boolean;
  data: Buffer;
}

export interface CallControl {
  signal?: AbortSignal;
}

interface NativeBufferResult {
  metaJson: string;
  data: Buffer;
}

interface NativeAddon {
  loadLibrary(libPath: string): void;
  version(): string;
  abiVersion(): number;
  createCancelToken(): unknown;
  cancelToken(token: unknown): void;
  inspectBytes(input: Uint8Array): Promise<string>;
  previewBytes(input: Uint8Array, maxEdge: number, token: unknown): Promise<NativeBufferResult>;
  convertBytes(input: Uint8Array, optionsJson: string | null, token: unknown): Promise<NativeBufferResult>;
  sessionCreateBytes(input: Uint8Array): Promise<unknown>;
  sessionConvertBytes(handle: unknown, optionsJson: string | null, token: unknown): Promise<NativeBufferResult>;
  sessionConvertAnimationBytes(handle: unknown, optionsJson: string | null, token: unknown): Promise<NativeBufferResult>;
  sessionDestroy(handle: unknown): void;
}

const require = createRequire(import.meta.url);
const __dirname = dirname(fileURLToPath(import.meta.url));
const pkgRoot = resolve(__dirname, '..');
const repoRoot = resolve(pkgRoot, '..', '..');

function sharedLibName(): string {
  if (process.platform === 'win32') return 'jxrc.dll';
  if (process.platform === 'darwin') return 'libjxrc.0.dylib';
  return 'libjxrc.so.0';
}

function findFirstExisting(candidates: Array<string | null | undefined>, label: string): string {
  for (const c of candidates) {
    if (c && existsSync(c)) return c;
  }
  throw new Error(`Cannot locate ${label}. Searched:\n${candidates.filter(Boolean).join('\n')}`);
}

const addonPath = findFirstExisting(
  [
    process.env.JXRC_ADDON_PATH,
    join(pkgRoot, 'jxrc_napi.node'),
    join(__dirname, 'jxrc_napi.node'),
    join(repoRoot, 'build', 'jxrc_napi.node'),
  ],
  'jxrc_napi.node'
);

const libName = sharedLibName();
const libPath = findFirstExisting(
  [
    process.env.JXRC_LIB_PATH,
    join(pkgRoot, libName),
    join(__dirname, libName),
    join(repoRoot, 'build', libName),
    process.platform === 'darwin' ? join(repoRoot, 'build', 'libjxrc.dylib') : null,
    process.platform === 'linux' ? join(repoRoot, 'build', 'libjxrc.so') : null,
  ],
  libName
);

const native = require(addonPath) as NativeAddon;
native.loadLibrary(libPath);

function assertUint8Array(input: unknown): asserts input is Uint8Array {
  if (!(input instanceof Uint8Array)) {
    throw new TypeError('input must be a Buffer or Uint8Array');
  }
}

function withSignal<T>(signal: AbortSignal | undefined, fn: (token: unknown) => Promise<T>): Promise<T> {
  if (!signal) return fn(null);
  if (signal.aborted) {
    const err = new Error('Operation cancelled') as Error & { code?: string };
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

export function getLibraryPath(): string {
  return libPath;
}

export function getAddonPath(): string {
  return addonPath;
}

export function version(): string {
  return native.version();
}

export function abiVersion(): number {
  return native.abiVersion();
}

export async function inspect(input: Uint8Array): Promise<ImageInfo> {
  assertUint8Array(input);
  const json = await native.inspectBytes(input);
  return JSON.parse(json) as ImageInfo;
}

export async function preview(
  input: Uint8Array,
  { maxEdge = 384, signal }: { maxEdge?: number; signal?: AbortSignal } = {}
): Promise<PreviewResult> {
  assertUint8Array(input);
  return withSignal(signal, async (token) => {
    const res = await native.previewBytes(input, maxEdge, token);
    const meta = JSON.parse(res.metaJson) as { width: number; height: number; source: ImageInfo };
    return {
      width: meta.width,
      height: meta.height,
      rgba: res.data,
      source: meta.source,
    };
  });
}

export async function convert(
  input: Uint8Array,
  options: ConvertOptions = {},
  { signal }: CallControl = {}
): Promise<ConvertResult> {
  assertUint8Array(input);
  const optionsJson = options ? JSON.stringify(options) : null;
  return withSignal(signal, async (token) => {
    const res = await native.convertBytes(input, optionsJson, token);
    const meta = JSON.parse(res.metaJson) as Omit<ConvertResult, 'data'>;
    return {
      ...meta,
      data: res.data,
    };
  });
}

export class ConversionSession {
  #handle: unknown;

  private constructor(handle: unknown) {
    this.#handle = handle;
  }

  static async create(input: Uint8Array): Promise<ConversionSession> {
    assertUint8Array(input);
    const handle = await native.sessionCreateBytes(input);
    return new ConversionSession(handle);
  }

  async convert(options: ConvertOptions = {}, { signal }: CallControl = {}): Promise<ConvertResult> {
    if (!this.#handle) throw new Error('ConversionSession is closed');
    const optionsJson = options ? JSON.stringify(options) : null;
    return withSignal(signal, async (token) => {
      const res = await native.sessionConvertBytes(this.#handle, optionsJson, token);
      const meta = JSON.parse(res.metaJson) as Omit<ConvertResult, 'data'>;
      return {
        ...meta,
        data: res.data,
      };
    });
  }

  async convertAnimation(options: ConvertOptions = {}, { signal }: CallControl = {}): Promise<ConvertResult> {
    if (!this.#handle) throw new Error('ConversionSession is closed');
    const optionsJson = options ? JSON.stringify(options) : null;
    return withSignal(signal, async (token) => {
      const res = await native.sessionConvertAnimationBytes(this.#handle, optionsJson, token);
      const meta = JSON.parse(res.metaJson) as Omit<ConvertResult, 'data'>;
      return {
        ...meta,
        data: res.data,
      };
    });
  }

  close(): void {
    if (this.#handle) {
      native.sessionDestroy(this.#handle);
      this.#handle = null;
    }
  }

  [Symbol.dispose](): void {
    this.close();
  }
}
