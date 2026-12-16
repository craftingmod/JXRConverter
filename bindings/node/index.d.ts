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

export function getLibraryPath(): string;
export function getAddonPath(): string;
export function version(): string;
export function abiVersion(): number;
export function inspect(input: Uint8Array): Promise<ImageInfo>;
export function preview(
  input: Uint8Array,
  options?: { maxEdge?: number; signal?: AbortSignal }
): Promise<PreviewResult>;
export function convert(
  input: Uint8Array,
  options?: ConvertOptions,
  control?: CallControl
): Promise<ConvertResult>;

export class ConversionSession {
  static create(input: Uint8Array): Promise<ConversionSession>;
  convert(options?: ConvertOptions, control?: CallControl): Promise<ConvertResult>;
  convertAnimation(options?: ConvertOptions, control?: CallControl): Promise<ConvertResult>;
  close(): void;
  [Symbol.dispose](): void;
}
