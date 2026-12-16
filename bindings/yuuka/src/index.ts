import { concurrency } from './concurrency.js';
import { JxrcError } from './errors.js';
import { getAddonPath, getLibraryPath, native } from './native.js';
import { YuukaPipeline } from './pipeline.js';

export type {
  AvifChroma,
  AvifOptions,
  ConvertMeta,
  ExportColorSpace,
  GainMapConfig,
  GainMapReconstruction,
  ImageInfo,
  JpegOptions,
  JxlOptions,
  PngOptions,
  Preset,
  PreviewResult,
  RawControls,
  SdrColorMapping,
  SdrToneMapper,
  ToBufferOptions,
  ToBufferResult,
  ToFileOptions,
  ToneMapOptions,
  TransparencyBackground,
  WebpOptions,
} from './types.js';

export function version(): string {
  return native.version();
}

export function abiVersion(): number {
  return native.abiVersion();
}

export interface YuukaFn {
  (input: string | Uint8Array): YuukaPipeline;
  concurrency: typeof concurrency;
  version: typeof version;
  abiVersion: typeof abiVersion;
  getLibraryPath: typeof getLibraryPath;
  getAddonPath: typeof getAddonPath;
  JxrcError: typeof JxrcError;
  YuukaPipeline: typeof YuukaPipeline;
}

function createYuukaPipeline(input: string | Uint8Array): YuukaPipeline {
  return new YuukaPipeline(input);
}

export const yuuka: YuukaFn = Object.assign(createYuukaPipeline, {
  concurrency,
  version,
  abiVersion,
  getLibraryPath,
  getAddonPath,
  JxrcError,
  YuukaPipeline,
});

export {
  YuukaPipeline,
  JxrcError,
  concurrency,
  getLibraryPath,
  getAddonPath,
};

export default yuuka;
