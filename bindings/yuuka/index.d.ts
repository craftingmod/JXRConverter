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

export interface AvifOptions {
  hdr?: false | 'sdr' | 'pq' | 'hlg' | 'gainmap';
  preset?: Preset;
  quality?: number;
  depth?: 8 | 10 | 12;
  speed?: number;
  chroma?: AvifChroma;
  downsizeGainmap?: boolean;
}

export interface JxlOptions {
  hdr?: false | 'sdr' | 'linear' | 'scrgb' | 'pq' | 'hlg' | 'gainmap';
  preset?: Preset;
  quality?: number;
  distance?: number;
  effort?: number;
  downsizeGainmap?: boolean;
  jpegTranscoding?: boolean;
}

export interface JpegOptions {
  hdr?: false | 'sdr' | 'gainmap';
  preset?: Preset;
  quality?: number;
  downsizeGainmap?: boolean;
}

export interface PngOptions {
  hdr?: false | 'sdr' | 'pq' | 'hdr' | 'hlg';
  depth?: 8 | 16;
  autoBitDepth?: boolean;
}

export interface WebpOptions {
  preset?: Preset;
  quality?: number;
}

export interface ToneMapOptions {
  mapper?: SdrToneMapper;
  colorMapping?: SdrColorMapping;
  shadows?: number;
  midtones?: number;
  highlights?: number;
  shoulder?: number;
  hdrRangeNits?: number;
  autoToneCurve?: boolean;
  autoHdrRange?: boolean;
}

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

export interface GainMapConfig {
  reconstruction?: GainMapReconstruction;
  scale?: number;
  distance?: number;
  quality?: number;
  depth?: 8 | 10 | 12;
  channels?: 'auto' | 'rgb' | 'mono';
  jxlMode?: 'auto' | 'modular' | 'xyb-vardct' | 'non-xyb-vardct';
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

export interface ConvertMeta {
  width: number;
  height: number;
  gainmap: boolean;
  transfer: number;
  encoding: string;
  skipped: boolean;
  colorFallback: boolean;
}

export interface ToBufferResult {
  data: Buffer;
  info: ConvertMeta;
}

export interface ToBufferOptions {
  resolveWithObject?: boolean;
  signal?: AbortSignal;
}

export interface ToFileOptions {
  overwrite?: boolean;
  signal?: AbortSignal;
}

export class JxrcError extends Error {
  code: string;
  constructor(code: string, message?: string, cause?: unknown);
}

export class YuukaPipeline {
  constructor(input: string | Uint8Array);

  preserve(): this;
  process(): this;
  animated(enabled?: boolean): this;
  resize(maxEdgeOrOpts: number | { maxEdge?: number } | null | undefined): this;
  exposure(stops: number): this;
  toneMap(opts?: boolean | ToneMapOptions): this;
  colorSpace(cs: ExportColorSpace): this;
  srgbClamp(enabled?: boolean): this;
  extendedBt2020(enabled?: boolean): this;
  convertGamut(enabled?: boolean): this;
  flatten(background?: 'white' | 'black'): this;
  transparencyBackground(bg: TransparencyBackground): this;
  keepExif(enabled?: boolean): this;
  jpegTranscoding(enabled?: boolean): this;
  raw(rawOpts: RawControls): this;
  gainMap(gmOpts: GainMapConfig): this;
  threads(n: number): this;
  options(rawOpts: Record<string, unknown>): this;

  avif(opts?: AvifOptions): this;
  jxl(opts?: JxlOptions): this;
  jpeg(opts?: JpegOptions): this;
  png(opts?: PngOptions): this;
  webp(opts?: WebpOptions): this;

  clone(): YuukaPipeline;

  metadata(): Promise<ImageInfo>;
  preview(options?: { maxEdge?: number; signal?: AbortSignal }): Promise<PreviewResult>;

  toBuffer(): Promise<Buffer>;
  toBuffer(options: { resolveWithObject?: false; signal?: AbortSignal }): Promise<Buffer>;
  toBuffer(options: { resolveWithObject: true; signal?: AbortSignal }): Promise<ToBufferResult>;
  toBuffer(options?: ToBufferOptions): Promise<Buffer | ToBufferResult>;

  toFile(outputPath: string, options?: ToFileOptions): Promise<ConvertMeta>;

  close(): void;
  [Symbol.dispose](): void;
}

export function yuuka(input: string | Uint8Array): YuukaPipeline;
export namespace yuuka {
  export function concurrency(n?: number): number;
  export function version(): string;
  export function abiVersion(): number;
  export function getLibraryPath(): string;
  export function getAddonPath(): string;
  export { YuukaPipeline, JxrcError };
}

export function concurrency(n?: number): number;
export function version(): string;
export function abiVersion(): number;
export function getLibraryPath(): string;
export function getAddonPath(): string;

export default yuuka;
