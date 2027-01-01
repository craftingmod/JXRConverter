import { concurrency } from "../core/dist/index.js"
import { JxrcError } from "./errors.js"
import { getAddonPath, getBackend, getLibraryPath, backend } from "./native.js"
import { YuukaPipeline } from "./pipeline.js"

export type {
  AvifChroma,
  AvifOptions,
  ConvertMeta,
  CropRegion,
  ExportColorSpace,
  FlipMode,
  GainMapConfig,
  GainMapReconstruction,
  ImageInfo,
  JpegOptions,
  JxlOptions,
  PngOptions,
  Preset,
  PreviewResult,
  RawControls,
  RotateDegrees,
  SdrColorMapping,
  SdrToneMapper,
  ToBufferOptions,
  ToBufferResult,
  ToFileOptions,
  ToneMapOptions,
  TransparencyBackground,
  WebpOptions,
} from "./types.js"

export function version(): string {
  return backend.version()
}

export function abiVersion(): number {
  return backend.abiVersion()
}

export interface YuukaFn {
  (input: string | Uint8Array): YuukaPipeline
  concurrency: typeof concurrency
  version: typeof version
  abiVersion: typeof abiVersion
  getBackend: typeof getBackend
  getLibraryPath: typeof getLibraryPath
  getAddonPath: typeof getAddonPath
  JxrcError: typeof JxrcError
  YuukaPipeline: typeof YuukaPipeline
}

function createYuukaPipeline(input: string | Uint8Array): YuukaPipeline {
  return new YuukaPipeline(input)
}

export const yuuka: YuukaFn = Object.assign(createYuukaPipeline, {
  concurrency,
  version,
  abiVersion,
  getBackend,
  getLibraryPath,
  getAddonPath,
  JxrcError,
  YuukaPipeline,
})

export { YuukaPipeline, JxrcError, concurrency, getLibraryPath, getAddonPath, getBackend }

export default yuuka
