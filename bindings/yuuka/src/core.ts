import { JxrcError, normalizeError } from "./errors.js";
import {
  getAddonPath,
  getLibraryPath,
  native,
  withAbortSignal,
} from "./native.js";
import type {
  AvifChroma,
  ConvertMeta,
  ExportColorSpace,
  GainMapReconstruction,
  ImageInfo,
  Preset,
  PreviewResult,
  RawControls,
  SdrColorMapping,
  SdrToneMapper,
  TransparencyBackground,
} from "./types.js";

export type {
  AvifChroma,
  ConvertMeta,
  ExportColorSpace,
  GainMapReconstruction,
  ImageInfo,
  Preset,
  PreviewResult,
  RawControls,
  SdrColorMapping,
  SdrToneMapper,
  TransparencyBackground,
};

export type Mode = "preserve" | "process";

export type Target =
  | "jpeg"
  | "jpeg-gainmap"
  | "jxl"
  | "jxl-linear"
  | "jxl-scrgb"
  | "jxl-pq"
  | "jxl-hlg"
  | "jxl-gainmap"
  | "avif"
  | "avif-pq"
  | "avif-hlg"
  | "avif-gainmap"
  | "png"
  | "png-hdr"
  | "png-pq"
  | "png-hlg"
  | "webp";

export interface GainMapOptions {
  scale?: number;
  distance?: number;
  quality?: number;
  depth?: 8 | 10 | 12;
  channels?: "auto" | "rgb" | "mono";
  jxlMode?: "auto" | "modular" | "xyb-vardct" | "non-xyb-vardct";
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

export interface ConvertResult extends ConvertMeta {
  data: Buffer;
}

export interface CallControl {
  signal?: AbortSignal;
}

function assertUint8Array(input: unknown): asserts input is Uint8Array {
  if (!(input instanceof Uint8Array)) {
    throw new JxrcError(
      "JXRC_ERR_INVALID_ARG",
      "input must be a Buffer or Uint8Array",
    );
  }
}

function parseConvertResult(metaJson: string, data: Buffer): ConvertResult {
  const meta = JSON.parse(metaJson) as ConvertMeta;
  return { ...meta, data };
}

export { getLibraryPath, getAddonPath, JxrcError };

export function version(): string {
  return native.version();
}

export function abiVersion(): number {
  return native.abiVersion();
}

export async function inspect(input: Uint8Array): Promise<ImageInfo> {
  assertUint8Array(input);
  try {
    const json = await native.inspectBytes(input);
    return JSON.parse(json) as ImageInfo;
  } catch (err) {
    throw normalizeError(err);
  }
}

export async function preview(
  input: Uint8Array,
  { maxEdge = 384, signal }: { maxEdge?: number; signal?: AbortSignal } = {},
): Promise<PreviewResult> {
  assertUint8Array(input);
  return withAbortSignal(signal, async (token) => {
    const res = await native.previewBytes(input, maxEdge, token);
    const meta = JSON.parse(res.metaJson) as {
      width: number;
      height: number;
      source: ImageInfo;
    };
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
  { signal }: CallControl = {},
): Promise<ConvertResult> {
  assertUint8Array(input);
  const optionsJson = options ? JSON.stringify(options) : null;
  return withAbortSignal(signal, async (token) => {
    const res = await native.convertBytes(input, optionsJson, token);
    return parseConvertResult(res.metaJson, res.data);
  });
}

export class ConversionSession {
  #handle: unknown;

  private constructor(handle: unknown) {
    this.#handle = handle;
  }

  static async create(input: Uint8Array): Promise<ConversionSession> {
    assertUint8Array(input);
    try {
      const handle = await native.sessionCreateBytes(input);
      return new ConversionSession(handle);
    } catch (err) {
      throw normalizeError(err);
    }
  }

  async convert(
    options: ConvertOptions = {},
    { signal }: CallControl = {},
  ): Promise<ConvertResult> {
    if (!this.#handle) {
      throw new JxrcError("JXRC_SESSION_CLOSED", "ConversionSession is closed");
    }
    const optionsJson = options ? JSON.stringify(options) : null;
    return withAbortSignal(signal, async (token) => {
      const res = await native.sessionConvertBytes(
        this.#handle,
        optionsJson,
        token,
      );
      return parseConvertResult(res.metaJson, res.data);
    });
  }

  async convertAnimation(
    options: ConvertOptions = {},
    { signal }: CallControl = {},
  ): Promise<ConvertResult> {
    if (!this.#handle) {
      throw new JxrcError("JXRC_SESSION_CLOSED", "ConversionSession is closed");
    }
    const optionsJson = options ? JSON.stringify(options) : null;
    return withAbortSignal(signal, async (token) => {
      const res = await native.sessionConvertAnimationBytes(
        this.#handle,
        optionsJson,
        token,
      );
      return parseConvertResult(res.metaJson, res.data);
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
