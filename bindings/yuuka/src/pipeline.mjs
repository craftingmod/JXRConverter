import { existsSync } from 'node:fs';
import { readFile, rename, unlink, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { defaultThreadsForJob, runWithConcurrency } from './concurrency.mjs';
import { JxrcError, normalizeError } from './errors.mjs';
import { mapAvif, mapJpeg, mapJxl, mapPng, mapWebp } from './formats.mjs';
import { native, withAbortSignal } from './native.mjs';

class SharedSource {
  #inputBytes = null;
  #inputPath = null;
  #sessionHandle = null;
  #sessionPromise = null;
  #mutexChain = Promise.resolve();
  #closed = false;

  constructor(input) {
    if (typeof input === 'string') {
      this.#inputPath = input;
    } else if (input instanceof Uint8Array) {
      this.#inputBytes = input;
    } else {
      throw new JxrcError('JXRC_ERR_INVALID_ARG', 'Input must be a file path string, Buffer, or Uint8Array');
    }
  }

  get inputPath() {
    return this.#inputPath;
  }

  async getBytes() {
    if (this.#inputBytes) return this.#inputBytes;
    this.#inputBytes = await readFile(this.#inputPath);
    return this.#inputBytes;
  }

  async #ensureSession() {
    if (this.#closed) {
      throw new JxrcError('JXRC_SESSION_CLOSED', 'Pipeline session is closed');
    }
    if (this.#sessionHandle) return this.#sessionHandle;
    if (!this.#sessionPromise) {
      this.#sessionPromise = (async () => {
        const bytes = await this.getBytes();
        const handle = await native.sessionCreateBytes(bytes);
        if (this.#closed) {
          native.sessionDestroy(handle);
          throw new JxrcError('JXRC_SESSION_CLOSED', 'Pipeline session is closed');
        }
        this.#sessionHandle = handle;
        return handle;
      })().catch((e) => {
        this.#sessionPromise = null;
        throw normalizeError(e);
      });
    }
    return this.#sessionPromise;
  }

  runExclusive(fn) {
    const run = this.#mutexChain.then(async () => {
      const handle = await this.#ensureSession();
      return fn(handle);
    });
    this.#mutexChain = run.catch(() => {});
    return run;
  }

  close() {
    this.#closed = true;
    if (this.#sessionHandle) {
      native.sessionDestroy(this.#sessionHandle);
      this.#sessionHandle = null;
    }
  }
}

function deepCloneOpts(opts) {
  return JSON.parse(JSON.stringify(opts));
}

export class YuukaPipeline {
  #source;
  #opts;
  #modeExplicit;
  #animatedMode;
  #isShared;

  constructor(input, internalState = null) {
    if (internalState) {
      this.#source = internalState.source;
      this.#opts = internalState.opts;
      this.#modeExplicit = internalState.modeExplicit;
      this.#animatedMode = internalState.animatedMode;
      this.#isShared = internalState.isShared;
    } else {
      this.#source = new SharedSource(input);
      this.#opts = {};
      this.#modeExplicit = false;
      this.#animatedMode = false;
      this.#isShared = false;
    }
  }

  #ensureProcessMode() {
    if (!this.#modeExplicit) {
      this.#opts.mode = 'process';
    }
  }

  #buildFinalOptions() {
    const out = deepCloneOpts(this.#opts);
    if (out.threads === undefined) {
      out.threads = defaultThreadsForJob();
    }
    return out;
  }

  preserve() {
    this.#opts.mode = 'preserve';
    this.#modeExplicit = true;
    return this;
  }

  process() {
    this.#opts.mode = 'process';
    this.#modeExplicit = true;
    return this;
  }

  animated(enabled = true) {
    this.#animatedMode = Boolean(enabled);
    return this;
  }

  resize(maxEdgeOrOpts) {
    let maxEdge = maxEdgeOrOpts;
    if (maxEdgeOrOpts && typeof maxEdgeOrOpts === 'object') {
      maxEdge = maxEdgeOrOpts.maxEdge;
    }
    if (maxEdge === undefined || maxEdge === null) {
      delete this.#opts.maxEdge;
      return this;
    }
    this.#opts.maxEdge = maxEdge;
    this.#ensureProcessMode();
    return this;
  }

  exposure(stops) {
    this.#opts.exposure = stops;
    this.#ensureProcessMode();
    return this;
  }

  toneMap(opts = true) {
    if (opts === false) {
      this.#opts.sdrToneMap = false;
      return this;
    }
    this.#opts.sdrToneMap = true;
    this.#ensureProcessMode();
    if (opts && typeof opts === 'object') {
      if (opts.mapper !== undefined) this.#opts.sdrToneMapper = opts.mapper;
      if (opts.colorMapping !== undefined) this.#opts.sdrColorMapping = opts.colorMapping;
      if (opts.shadows !== undefined) this.#opts.sdrShadows = opts.shadows;
      if (opts.midtones !== undefined) this.#opts.sdrMidtones = opts.midtones;
      if (opts.highlights !== undefined) this.#opts.sdrHighlights = opts.highlights;
      if (opts.shoulder !== undefined) this.#opts.sdrShoulder = opts.shoulder;
      if (opts.hdrRangeNits !== undefined) this.#opts.sdrHdrRangeNits = opts.hdrRangeNits;
      if (opts.autoToneCurve !== undefined) this.#opts.sdrAutoToneCurve = opts.autoToneCurve;
      if (opts.autoHdrRange !== undefined) this.#opts.sdrAutoHdrRange = opts.autoHdrRange;
    }
    return this;
  }

  colorSpace(cs) {
    this.#opts.exportColorSpace = cs;
    return this;
  }

  srgbClamp(enabled = true) {
    this.#opts.srgbClamp = Boolean(enabled);
    if (enabled) this.#ensureProcessMode();
    return this;
  }

  extendedBt2020(enabled = true) {
    this.#opts.extendedBt2020 = Boolean(enabled);
    if (!enabled) this.#ensureProcessMode();
    return this;
  }

  convertGamut(enabled = true) {
    this.#opts.convertGamut = Boolean(enabled);
    return this;
  }

  flatten(background = 'black') {
    if (background === 'white') {
      this.#opts.transparencyBackground = 'white-remove-alpha';
    } else if (background === 'black') {
      this.#opts.transparencyBackground = 'black-remove-alpha';
    } else {
      throw new JxrcError('JXRC_ERR_INVALID_ARG', `Invalid flatten background: ${background}`);
    }
    this.#ensureProcessMode();
    return this;
  }

  transparencyBackground(bg) {
    this.#opts.transparencyBackground = bg;
    return this;
  }

  keepExif(enabled = true) {
    this.#opts.keepExif = Boolean(enabled);
    return this;
  }

  jpegTranscoding(enabled = true) {
    this.#opts.jpegTranscoding = Boolean(enabled);
    return this;
  }

  raw(rawOpts = {}) {
    this.#opts.raw = { ...(this.#opts.raw || {}), ...rawOpts };
    this.#ensureProcessMode();
    return this;
  }

  gainMap(gmOpts = {}) {
    const { reconstruction, ...rest } = gmOpts;
    if (reconstruction !== undefined) {
      this.#opts.gainMapReconstruction = reconstruction;
    }
    if (Object.keys(rest).length > 0) {
      this.#opts.gainMap = { ...(this.#opts.gainMap || {}), ...rest };
      this.#ensureProcessMode();
    }
    return this;
  }

  threads(n) {
    this.#opts.threads = n;
    return this;
  }

  options(rawOpts = {}) {
    if (rawOpts.mode !== undefined) {
      this.#modeExplicit = true;
    }
    Object.assign(this.#opts, rawOpts);
    return this;
  }

  avif(opts = {}) {
    const mapped = mapAvif(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  jxl(opts = {}) {
    const mapped = mapJxl(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  jpeg(opts = {}) {
    const mapped = mapJpeg(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  png(opts = {}) {
    const mapped = mapPng(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  webp(opts = {}) {
    const mapped = mapWebp(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  clone() {
    this.#isShared = true;
    return new YuukaPipeline(null, {
      source: this.#source,
      opts: deepCloneOpts(this.#opts),
      modeExplicit: this.#modeExplicit,
      animatedMode: this.#animatedMode,
      isShared: true,
    });
  }

  async metadata() {
    return runWithConcurrency(async () => {
      try {
        const bytes = await this.#source.getBytes();
        const json = await native.inspectBytes(bytes);
        return JSON.parse(json);
      } catch (e) {
        throw normalizeError(e);
      }
    });
  }

  async preview({ maxEdge = 384, signal } = {}) {
    return runWithConcurrency(() =>
      withAbortSignal(signal, async (token) => {
        const bytes = await this.#source.getBytes();
        const res = await native.previewBytes(bytes, maxEdge, token);
        const meta = JSON.parse(res.metaJson);
        return {
          width: meta.width,
          height: meta.height,
          rgba: res.data,
          source: meta.source,
        };
      })
    );
  }

  async toBuffer({ resolveWithObject = false, signal } = {}) {
    const finalOpts = this.#buildFinalOptions();
    const optionsJson = JSON.stringify(finalOpts);
    const useSession = this.#animatedMode || this.#isShared;

    const result = await runWithConcurrency(() =>
      withAbortSignal(signal, async (token) => {
        const res = useSession
          ? await this.#source.runExclusive((handle) =>
              this.#animatedMode
                ? native.sessionConvertAnimationBytes(handle, optionsJson, token)
                : native.sessionConvertBytes(handle, optionsJson, token)
            )
          : await native.convertBytes(await this.#source.getBytes(), optionsJson, token);

        const info = JSON.parse(res.metaJson);
        return { data: res.data, info };
      })
    );

    return resolveWithObject ? result : result.data;
  }

  async toFile(outputPath, { overwrite = true, signal } = {}) {
    if (typeof outputPath !== 'string' || outputPath.length === 0) {
      throw new JxrcError('JXRC_ERR_INVALID_ARG', 'outputPath must be a non-empty string');
    }

    if (this.#source.inputPath && !this.#isShared && !this.#animatedMode && !signal) {
      const finalOpts = this.#buildFinalOptions();
      finalOpts.overwrite = Boolean(overwrite);
      const optionsJson = JSON.stringify(finalOpts);
      return runWithConcurrency(async () => {
        try {
          const metaJson = await native.convertFile(this.#source.inputPath, outputPath, optionsJson);
          return JSON.parse(metaJson);
        } catch (e) {
          throw normalizeError(e);
        }
      });
    }

    if (!overwrite && existsSync(outputPath)) {
      return {
        width: 0,
        height: 0,
        gainmap: false,
        transfer: 0,
        encoding: '',
        skipped: true,
        colorFallback: false,
      };
    }

    const { data, info } = await this.toBuffer({ resolveWithObject: true, signal });
    const tmpPath = join(
      dirname(outputPath),
      `.yuuka-${process.pid}-${Date.now()}-${Math.random().toString(36).slice(2)}.tmp`
    );
    try {
      await writeFile(tmpPath, data);
      try {
        await rename(tmpPath, outputPath);
      } catch (err) {
        if (overwrite && (err?.code === 'EEXIST' || err?.code === 'EPERM')) {
          await unlink(outputPath).catch(() => {});
          await rename(tmpPath, outputPath);
        } else {
          throw err;
        }
      }
      return info;
    } catch (err) {
      await unlink(tmpPath).catch(() => {});
      throw normalizeError(err);
    }
  }

  close() {
    this.#source.close();
  }

  [Symbol.dispose]() {
    this.close();
  }
}
