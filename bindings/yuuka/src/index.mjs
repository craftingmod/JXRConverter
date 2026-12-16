import { concurrency } from './concurrency.mjs';
import { JxrcError } from './errors.mjs';
import { getAddonPath, getLibraryPath, native } from './native.mjs';
import { YuukaPipeline } from './pipeline.mjs';

export function yuuka(input) {
  return new YuukaPipeline(input);
}

export function version() {
  return native.version();
}

export function abiVersion() {
  return native.abiVersion();
}

yuuka.concurrency = concurrency;
yuuka.version = version;
yuuka.abiVersion = abiVersion;
yuuka.getLibraryPath = getLibraryPath;
yuuka.getAddonPath = getAddonPath;
yuuka.JxrcError = JxrcError;
yuuka.YuukaPipeline = YuukaPipeline;

export {
  YuukaPipeline,
  JxrcError,
  concurrency,
  getLibraryPath,
  getAddonPath,
};

export default yuuka;
