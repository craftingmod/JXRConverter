export type Preset = "lossless" | "high" | "medium" | "low" | "custom"
export type FlipMode = "none" | "horizontal" | "vertical" | "both"
export type RotateDegrees = 0 | 90 | 180 | 270
export interface CropRegion {
  left: number
  top: number
  width: number
  height: number
}
export type AvifChroma = "auto" | "444" | "420" | "422"
export type ExportColorSpace = "auto" | "preserve" | "srgb" | "display-p3" | "bt2020"
export type TransparencyBackground = "white" | "black" | "white-remove-alpha" | "black-remove-alpha"
export type GainMapReconstruction = "off" | "auto" | "full"
export type SdrToneMapper =
  | "reinhard"
  | "extended-reinhard"
  | "logarithmic"
  | "skiv"
  | "skiv-custom"
  | "skiv-manual"
  | "mpcvr"
export type SdrColorMapping = "max-rgb" | "luminance" | "per-channel" | "ictcp"

export interface AvifOptions {
  hdr?: false | "sdr" | "pq" | "hlg" | "gainmap"
  preset?: Preset
  quality?: number
  depth?: 8 | 10 | 12
  speed?: number
  chroma?: AvifChroma
  downsizeGainmap?: boolean
  progressive?: boolean
}

export interface JxlOptions {
  hdr?: false | "sdr" | "linear" | "scrgb" | "pq" | "hlg" | "gainmap"
  preset?: Preset
  quality?: number
  distance?: number
  effort?: number
  xyb?: boolean
  downsizeGainmap?: boolean
  jpegTranscoding?: boolean
  jpegTranscodingFallback?: boolean
  progressive?: boolean
}

export interface JpegOptions {
  hdr?: false | "sdr" | "gainmap"
  preset?: Preset
  quality?: number
  downsizeGainmap?: boolean
  progressive?: boolean
}

export interface PngOptions {
  hdr?: false | "sdr" | "pq" | "hdr" | "hlg"
  depth?: 8 | 16
  autoBitDepth?: boolean
}

export interface WebpOptions {
  preset?: Preset
  quality?: number
}

export interface ToneMapOptions {
  mapper?: SdrToneMapper
  colorMapping?: SdrColorMapping
  shadows?: number
  midtones?: number
  highlights?: number
  shoulder?: number
  hdrRangeNits?: number
  autoToneCurve?: boolean
  autoHdrRange?: boolean
}

export interface RawControls {
  hdrMode?: "source" | "boost" | "custom"
  exposure?: number
  whiteBalance?:
    | "camera"
    | "auto"
    | "daylight"
    | "cloudy"
    | "shade"
    | "tungsten"
    | "fluorescent"
    | "flash"
    | "kelvin"
    | number
  kelvin?: number
  highlightStops?: number
  shoulder?: number
  targetNits?: number
  shadows?: number
  midtones?: number
  highlights?: number
  cameraLook?: boolean
  linearHdr?: boolean
  autoExposure?: boolean
  autoExposureProtectHighlights?: boolean
}

export interface GainMapConfig {
  reconstruction?: GainMapReconstruction
  scale?: number
  distance?: number
  quality?: number
  depth?: 8 | 10 | 12
  channels?: "auto" | "rgb" | "mono"
  jxlMode?: "auto" | "modular" | "xyb-vardct" | "non-xyb-vardct"
}

export interface ImageInfo {
  width: number
  height: number
  bits: number
  raw: boolean
  gainmap: boolean
  hdr: boolean
  wideGamut: boolean
  format: string
  transfer: string
  primaries: string
  animated: boolean
  sourcePrimaries: "unspecified" | "bt709" | "display-p3" | "bt2020" | "custom"
  extendedRgb: boolean
  scrgb: boolean
}

export interface PreviewResult<TBytes extends Uint8Array = Uint8Array> {
  width: number
  height: number
  rgba: TBytes
  source: ImageInfo
}

export interface ConvertMeta {
  width: number
  height: number
  gainmap: boolean
  transfer: number
  encoding: string
  skipped: boolean
  colorFallback: boolean
}

export interface ToBufferResult<TBytes extends Uint8Array = Uint8Array> {
  data: TBytes
  info: ConvertMeta
}

export interface ToBufferOptions {
  resolveWithObject?: boolean
  signal?: AbortSignal
}

export interface ToFileOptions {
  overwrite?: boolean
  signal?: AbortSignal
}
