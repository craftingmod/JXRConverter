import { existsSync } from "node:fs";
import { readFile, rename, unlink, writeFile } from "node:fs/promises";
import { dirname, join } from "node:path";
import { defaultThreadsForJob, runWithConcurrency } from "./concurrency.js";
import { JxrcError, normalizeError } from "./errors.js";
import { mapAvif, mapJpeg, mapJxl, mapPng, mapWebp } from "./formats.js";
import { native, withAbortSignal } from "./native.js";
import type {
  AvifOptions,
  ConvertMeta,
  ExportColorSpace,
  GainMapConfig,
  ImageInfo,
  JpegOptions,
  JxlOptions,
  PngOptions,
  PreviewResult,
  RawControls,
  ToBufferOptions,
  ToBufferResult,
  ToFileOptions,
  ToneMapOptions,
  TransparencyBackground,
  WebpOptions,
} from "./types.js";

const CLONE_SYMBOL = Symbol("yuuka.clone");

class SharedSource {
  #inputBytes: Uint8Array | null = null;
  #inputPath: string | null = null;
  #sessionHandle: unknown = null;
  #sessionPromise: Promise<unknown> | null = null;
  #mutexChain: Promise<unknown> = Promise.resolve();
  #closed = false;

  constructor(input: string | Uint8Array) {
    if (typeof input === "string") {
      this.#inputPath = input;
    } else if (input instanceof Uint8Array) {
      this.#inputBytes = input;
    } else {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        "Input must be a file path string, Buffer, or Uint8Array",
      );
    }
  }

  get inputPath(): string | null {
    return this.#inputPath;
  }

  async getBytes(): Promise<Uint8Array> {
    if (this.#inputBytes) return this.#inputBytes;
    if (!this.#inputPath) {
      throw new JxrcError("JXRC_ERR_INVALID_ARG", "No input source available");
    }
    this.#inputBytes = await readFile(this.#inputPath);
    return this.#inputBytes;
  }

  async #ensureSession(): Promise<unknown> {
    if (this.#closed) {
      throw new JxrcError("JXRC_SESSION_CLOSED", "Pipeline session is closed");
    }
    if (this.#sessionHandle) return this.#sessionHandle;
    if (!this.#sessionPromise) {
      this.#sessionPromise = (async () => {
        const bytes = await this.getBytes();
        const handle = await native.sessionCreateBytes(bytes);
        if (this.#closed) {
          native.sessionDestroy(handle);
          throw new JxrcError(
            "JXRC_SESSION_CLOSED",
            "Pipeline session is closed",
          );
        }
        this.#sessionHandle = handle;
        return handle;
      })().catch((e: unknown) => {
        this.#sessionPromise = null;
        throw normalizeError(e);
      });
    }
    return this.#sessionPromise;
  }

  runExclusive<T>(fn: (handle: unknown) => Promise<T>): Promise<T> {
    const run = this.#mutexChain.then(async () => {
      const handle = await this.#ensureSession();
      return fn(handle);
    });
    this.#mutexChain = run.catch(() => {});
    return run;
  }

  close(): void {
    this.#closed = true;
    if (this.#sessionHandle) {
      native.sessionDestroy(this.#sessionHandle);
      this.#sessionHandle = null;
    }
  }
}

interface InternalPipelineState {
  source: SharedSource;
  opts: Record<string, unknown>;
  modeExplicit: boolean;
  animatedMode: boolean;
  isShared: boolean;
}

function deepCloneOpts(opts: Record<string, unknown>): Record<string, unknown> {
  return JSON.parse(JSON.stringify(opts)) as Record<string, unknown>;
}

export class YuukaPipeline {
  #source: SharedSource;
  #opts: Record<string, unknown>;
  #modeExplicit: boolean;
  #animatedMode: boolean;
  #isShared: boolean;

  constructor(input: string | Uint8Array, ...rest: unknown[]) {
    if ((input as unknown) === CLONE_SYMBOL) {
      const internalState = rest[0] as InternalPipelineState;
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

  #ensureProcessMode(): void {
    if (!this.#modeExplicit) {
      this.#opts.mode = "process";
    }
  }

  #buildFinalOptions(): Record<string, unknown> {
    const out = deepCloneOpts(this.#opts);
    if (out.threads === undefined) {
      out.threads = defaultThreadsForJob();
    }
    return out;
  }

  preserve(): this {
    this.#opts.mode = "preserve";
    this.#modeExplicit = true;
    return this;
  }

  process(): this {
    this.#opts.mode = "process";
    this.#modeExplicit = true;
    return this;
  }

  animated(enabled = true): this {
    this.#animatedMode = Boolean(enabled);
    return this;
  }

  resize(
    maxEdgeOrOpts: number | { maxEdge?: number } | null | undefined,
  ): this {
    let maxEdge: number | undefined | null;
    if (maxEdgeOrOpts && typeof maxEdgeOrOpts === "object") {
      maxEdge = maxEdgeOrOpts.maxEdge;
    } else {
      maxEdge = maxEdgeOrOpts;
    }
    if (maxEdge === undefined || maxEdge === null) {
      delete this.#opts.maxEdge;
      return this;
    }
    this.#opts.maxEdge = maxEdge;
    this.#ensureProcessMode();
    return this;
  }

  exposure(stops: number): this {
    this.#opts.exposure = stops;
    this.#ensureProcessMode();
    return this;
  }

  toneMap(opts: boolean | ToneMapOptions = true): this {
    if (opts === false) {
      this.#opts.sdrToneMap = false;
      return this;
    }
    this.#opts.sdrToneMap = true;
    this.#ensureProcessMode();
    if (opts && typeof opts === "object") {
      if (opts.mapper !== undefined) this.#opts.sdrToneMapper = opts.mapper;
      if (opts.colorMapping !== undefined)
        this.#opts.sdrColorMapping = opts.colorMapping;
      if (opts.shadows !== undefined) this.#opts.sdrShadows = opts.shadows;
      if (opts.midtones !== undefined) this.#opts.sdrMidtones = opts.midtones;
      if (opts.highlights !== undefined)
        this.#opts.sdrHighlights = opts.highlights;
      if (opts.shoulder !== undefined) this.#opts.sdrShoulder = opts.shoulder;
      if (opts.hdrRangeNits !== undefined)
        this.#opts.sdrHdrRangeNits = opts.hdrRangeNits;
      if (opts.autoToneCurve !== undefined)
        this.#opts.sdrAutoToneCurve = opts.autoToneCurve;
      if (opts.autoHdrRange !== undefined)
        this.#opts.sdrAutoHdrRange = opts.autoHdrRange;
    }
    return this;
  }

  colorSpace(cs: ExportColorSpace): this {
    this.#opts.exportColorSpace = cs;
    return this;
  }

  srgbClamp(enabled = true): this {
    this.#opts.srgbClamp = Boolean(enabled);
    if (enabled) this.#ensureProcessMode();
    return this;
  }

  extendedBt2020(enabled = true): this {
    this.#opts.extendedBt2020 = Boolean(enabled);
    if (!enabled) this.#ensureProcessMode();
    return this;
  }

  convertGamut(enabled = true): this {
    this.#opts.convertGamut = Boolean(enabled);
    return this;
  }

  flatten(background: "white" | "black" = "black"): this {
    if (background === "white") {
      this.#opts.transparencyBackground = "white-remove-alpha";
    } else if (background === "black") {
      this.#opts.transparencyBackground = "black-remove-alpha";
    } else {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        `Invalid flatten background: ${String(background)}`,
      );
    }
    this.#ensureProcessMode();
    return this;
  }

  transparencyBackground(bg: TransparencyBackground): this {
    this.#opts.transparencyBackground = bg;
    return this;
  }

  keepExif(enabled = true): this {
    this.#opts.keepExif = Boolean(enabled);
    return this;
  }

  jpegTranscoding(enabled = true): this {
    this.#opts.jpegTranscoding = Boolean(enabled);
    return this;
  }

  raw(rawOpts: RawControls = {}): this {
    const prevRaw =
      this.#opts.raw && typeof this.#opts.raw === "object"
        ? (this.#opts.raw as Record<string, unknown>)
        : {};
    this.#opts.raw = { ...prevRaw, ...rawOpts };
    this.#ensureProcessMode();
    return this;
  }

  gainMap(gmOpts: GainMapConfig = {}): this {
    const { reconstruction, ...rest } = gmOpts;
    if (reconstruction !== undefined) {
      this.#opts.gainMapReconstruction = reconstruction;
    }
    if (Object.keys(rest).length > 0) {
      const prevGm =
        this.#opts.gainMap && typeof this.#opts.gainMap === "object"
          ? (this.#opts.gainMap as Record<string, unknown>)
          : {};
      this.#opts.gainMap = { ...prevGm, ...rest };
      this.#ensureProcessMode();
    }
    return this;
  }

  threads(n: number): this {
    this.#opts.threads = n;
    return this;
  }

  options(rawOpts: Record<string, unknown> = {}): this {
    if (rawOpts.mode !== undefined) {
      this.#modeExplicit = true;
    }
    Object.assign(this.#opts, rawOpts);
    return this;
  }

  avif(opts: AvifOptions = {}): this {
    const mapped = mapAvif(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  jxl(opts: JxlOptions = {}): this {
    const mapped = mapJxl(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  jpeg(opts: JpegOptions = {}): this {
    const mapped = mapJpeg(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  png(opts: PngOptions = {}): this {
    const mapped = mapPng(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  webp(opts: WebpOptions = {}): this {
    const mapped = mapWebp(opts);
    Object.assign(this.#opts, mapped.opts);
    if (mapped.requiresProcess) this.#ensureProcessMode();
    return this;
  }

  clone(): YuukaPipeline {
    this.#isShared = true;
    const CloneCtor = YuukaPipeline as unknown as {
      new (token: symbol, state: InternalPipelineState): YuukaPipeline;
    };
    return new CloneCtor(CLONE_SYMBOL, {
      source: this.#source,
      opts: deepCloneOpts(this.#opts),
      modeExplicit: this.#modeExplicit,
      animatedMode: this.#animatedMode,
      isShared: true,
    });
  }

  async metadata(): Promise<ImageInfo> {
    return runWithConcurrency(async () => {
      try {
        const bytes = await this.#source.getBytes();
        const json = await native.inspectBytes(bytes);
        return JSON.parse(json) as ImageInfo;
      } catch (e: unknown) {
        throw normalizeError(e);
      }
    });
  }

  async preview({
    maxEdge = 384,
    signal,
  }: { maxEdge?: number; signal?: AbortSignal } = {}): Promise<PreviewResult> {
    return runWithConcurrency(() =>
      withAbortSignal(signal, async (token) => {
        const bytes = await this.#source.getBytes();
        const res = await native.previewBytes(bytes, maxEdge, token);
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
      }),
    );
  }

  toBuffer(): Promise<Buffer>;
  toBuffer(options: {
    resolveWithObject?: false;
    signal?: AbortSignal;
  }): Promise<Buffer>;
  toBuffer(options: {
    resolveWithObject: true;
    signal?: AbortSignal;
  }): Promise<ToBufferResult>;
  toBuffer(options?: ToBufferOptions): Promise<Buffer | ToBufferResult>;
  async toBuffer({
    resolveWithObject = false,
    signal,
  }: ToBufferOptions = {}): Promise<Buffer | ToBufferResult> {
    const finalOpts = this.#buildFinalOptions();
    const optionsJson = JSON.stringify(finalOpts);
    const useSession = this.#animatedMode || this.#isShared;

    const result = await runWithConcurrency(() =>
      withAbortSignal(signal, async (token) => {
        const res = useSession
          ? await this.#source.runExclusive((handle) =>
              this.#animatedMode
                ? native.sessionConvertAnimationBytes(
                    handle,
                    optionsJson,
                    token,
                  )
                : native.sessionConvertBytes(handle, optionsJson, token),
            )
          : await native.convertBytes(
              await this.#source.getBytes(),
              optionsJson,
              token,
            );

        const info = JSON.parse(res.metaJson) as ConvertMeta;
        return { data: res.data, info };
      }),
    );

    return resolveWithObject ? result : result.data;
  }

  async toFile(
    outputPath: string,
    { overwrite = true, signal }: ToFileOptions = {},
  ): Promise<ConvertMeta> {
    if (typeof outputPath !== "string" || outputPath.length === 0) {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        "outputPath must be a non-empty string",
      );
    }

    if (
      this.#source.inputPath &&
      !this.#isShared &&
      !this.#animatedMode &&
      !signal
    ) {
      const inputPath = this.#source.inputPath;
      const finalOpts = this.#buildFinalOptions();
      finalOpts.overwrite = Boolean(overwrite);
      const optionsJson = JSON.stringify(finalOpts);
      return runWithConcurrency(async () => {
        try {
          const metaJson = await native.convertFile(
            inputPath,
            outputPath,
            optionsJson,
          );
          return JSON.parse(metaJson) as ConvertMeta;
        } catch (e: unknown) {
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
        encoding: "",
        skipped: true,
        colorFallback: false,
      };
    }

    const { data, info } = await this.toBuffer({
      resolveWithObject: true,
      signal,
    });
    const tmpPath = join(
      dirname(outputPath),
      `.yuuka-${process.pid}-${Date.now()}-${Math.random().toString(36).slice(2)}.tmp`,
    );
    try {
      await writeFile(tmpPath, data);
      try {
        await rename(tmpPath, outputPath);
      } catch (err: unknown) {
        const code =
          err && typeof err === "object"
            ? (err as { code?: unknown }).code
            : undefined;
        if (overwrite && (code === "EEXIST" || code === "EPERM")) {
          await unlink(outputPath).catch(() => {});
          await rename(tmpPath, outputPath);
        } else {
          throw err;
        }
      }
      return info;
    } catch (err: unknown) {
      await unlink(tmpPath).catch(() => {});
      throw normalizeError(err);
    }
  }

  close(): void {
    this.#source.close();
  }

  [Symbol.dispose](): void {
    this.close();
  }
}
