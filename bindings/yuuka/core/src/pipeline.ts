import type { EngineBackend, PipelineRuntime } from "./backend.js"
import { defaultThreadsForJob, runWithConcurrency } from "./concurrency.js"
import { JxrcError, normalizeError } from "./errors.js"
import { mapAvif, mapJpeg, mapJxl, mapPng, mapWebp } from "./formats.js"
import type {
  AvifOptions,
  ConvertMeta,
  CropRegion,
  ExportColorSpace,
  FlipMode,
  GainMapConfig,
  ImageInfo,
  JpegOptions,
  JxlOptions,
  PngOptions,
  PreviewResult,
  RawControls,
  RotateDegrees,
  ToBufferOptions,
  ToBufferResult,
  ToneMapOptions,
  TransparencyBackground,
  WebpOptions,
} from "./types.js"

export const CLONE_SYMBOL = Symbol("yuuka.clone")

class SharedSource<TBytes extends Uint8Array> {
  #inputBytes: Uint8Array | null = null
  #inputPath: string | null = null
  #runtime: PipelineRuntime<TBytes>
  #sessionHandle: unknown = null
  #sessionPromise: Promise<unknown> | null = null
  #mutexChain: Promise<unknown> = Promise.resolve()
  #closed = false

  constructor(input: string | Uint8Array, runtime: PipelineRuntime<TBytes>) {
    this.#runtime = runtime
    if (typeof input === "string") {
      if (!runtime.readInputFile) {
        throw new JxrcError(
          "JXRC_ERR_INVALID_ARG",
          "File path input is not supported in this runtime; pass a Uint8Array",
        )
      }
      this.#inputPath = input
    } else if (input instanceof Uint8Array) {
      this.#inputBytes = input
    } else {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        "Input must be a file path string, Buffer, or Uint8Array",
      )
    }
  }

  get inputPath(): string | null {
    return this.#inputPath
  }

  async getBytes(): Promise<Uint8Array> {
    if (this.#inputBytes) return this.#inputBytes
    if (!this.#inputPath || !this.#runtime.readInputFile) {
      throw new JxrcError("JXRC_ERR_INVALID_ARG", "No input source available")
    }
    this.#inputBytes = await this.#runtime.readInputFile(this.#inputPath)
    return this.#inputBytes
  }

  async #ensureSession(): Promise<unknown> {
    if (this.#closed) {
      throw new JxrcError("JXRC_SESSION_CLOSED", "Pipeline session is closed")
    }
    if (this.#sessionHandle) return this.#sessionHandle
    if (!this.#sessionPromise) {
      this.#sessionPromise = (async () => {
        const bytes = await this.getBytes()
        const handle = await this.#runtime.backend.sessionCreateBytes(bytes)
        if (this.#closed) {
          this.#runtime.backend.sessionDestroy(handle)
          throw new JxrcError("JXRC_SESSION_CLOSED", "Pipeline session is closed")
        }
        this.#sessionHandle = handle
        return handle
      })().catch((e: unknown) => {
        this.#sessionPromise = null
        throw normalizeError(e)
      })
    }
    return this.#sessionPromise
  }

  runExclusive<T>(fn: (handle: unknown) => Promise<T>): Promise<T> {
    const run = this.#mutexChain.then(async () => {
      const handle = await this.#ensureSession()
      return fn(handle)
    })
    this.#mutexChain = run.catch(() => {})
    return run
  }

  close(): void {
    this.#closed = true
    if (this.#sessionHandle) {
      this.#runtime.backend.sessionDestroy(this.#sessionHandle)
      this.#sessionHandle = null
    }
  }
}

export interface InternalPipelineState<TBytes extends Uint8Array = Uint8Array> {
  source: SharedSource<TBytes>
  runtime: PipelineRuntime<TBytes>
  opts: Record<string, unknown>
  modeExplicit: boolean
  animatedMode: boolean
  isShared: boolean
}

function deepCloneOpts(opts: Record<string, unknown>): Record<string, unknown> {
  return JSON.parse(JSON.stringify(opts)) as Record<string, unknown>
}

export class CorePipeline<TBytes extends Uint8Array = Uint8Array> {
  #source: SharedSource<TBytes>
  #runtime: PipelineRuntime<TBytes>
  #opts: Record<string, unknown>
  #modeExplicit: boolean
  #animatedMode: boolean
  #isShared: boolean

  constructor(input: string | Uint8Array, runtime: PipelineRuntime<TBytes>, ...rest: unknown[]) {
    if ((input as unknown) === CLONE_SYMBOL) {
      const internalState = rest[0] as InternalPipelineState<TBytes>
      this.#source = internalState.source
      this.#runtime = internalState.runtime
      this.#opts = internalState.opts
      this.#modeExplicit = internalState.modeExplicit
      this.#animatedMode = internalState.animatedMode
      this.#isShared = internalState.isShared
    } else {
      this.#source = new SharedSource(input, runtime)
      this.#runtime = runtime
      this.#opts = {}
      this.#modeExplicit = false
      this.#animatedMode = false
      this.#isShared = false
    }
  }

  protected getRuntime(): PipelineRuntime<TBytes> {
    return this.#runtime
  }

  protected getBackend(): EngineBackend<TBytes> {
    return this.#runtime.backend
  }

  protected getSourceInputPath(): string | null {
    return this.#source.inputPath
  }

  protected isShared(): boolean {
    return this.#isShared
  }

  protected isAnimatedMode(): boolean {
    return this.#animatedMode
  }

  protected buildFinalOptions(): Record<string, unknown> {
    const out = deepCloneOpts(this.#opts)
    if (out.threads === undefined) {
      out.threads = defaultThreadsForJob()
    }
    return out
  }

  protected createCloneState(): InternalPipelineState<TBytes> {
    this.#isShared = true
    return {
      source: this.#source,
      runtime: this.#runtime,
      opts: deepCloneOpts(this.#opts),
      modeExplicit: this.#modeExplicit,
      animatedMode: this.#animatedMode,
      isShared: true,
    }
  }

  #ensureProcessMode(): void {
    if (!this.#modeExplicit) {
      this.#opts.mode = "process"
    }
  }

  preserve(): this {
    this.#opts.mode = "preserve"
    this.#modeExplicit = true
    return this
  }

  process(): this {
    this.#opts.mode = "process"
    this.#modeExplicit = true
    return this
  }

  animated(enabled = true): this {
    this.#animatedMode = Boolean(enabled)
    return this
  }

  /**
   * Crop in EXIF-normalized coordinates before rotate, flip, and resize.
   * Pass a `CropRegion` object (`{ left, top, width, height }`), a `"WxH+X+Y"` string,
   * or `null`/`undefined` to clear.
   */
  crop(region: CropRegion | string | null | undefined): this {
    if (region === undefined || region === null) {
      delete this.#opts.crop
      return this
    }
    this.#opts.crop =
      typeof region === "string"
        ? region
        : {
            left: region.left,
            top: region.top,
            width: region.width,
            height: region.height,
          }
    this.#ensureProcessMode()
    return this
  }

  /**
   * Rotate clockwise by 0, 90, 180, or 270 degrees (applied after crop, before flip).
   */
  rotate(degrees: RotateDegrees | null | undefined): this {
    if (degrees === undefined || degrees === null || degrees === 0) {
      delete this.#opts.rotate
      return this
    }
    this.#opts.rotate = degrees
    this.#ensureProcessMode()
    return this
  }

  /**
   * Flip horizontally, vertically, or both (applied after crop and rotate).
   */
  flip(mode: FlipMode | "h" | "v" | null | undefined): this {
    if (mode === undefined || mode === null || mode === "none") {
      delete this.#opts.flip
      return this
    }
    this.#opts.flip = mode
    this.#ensureProcessMode()
    return this
  }

  #applyResize(
    maxEdgeOrOpts:
      | number
      | string
      | {
          maxEdge?: number | string
          maxWidth?: number
          maxHeight?: number
          maxResolution?: number | string
        }
      | null
      | undefined,
    keys: {
      maxEdge: string
      maxWidth: string
      maxHeight: string
      maxResolution: string
    },
  ): this {
    if (maxEdgeOrOpts === undefined || maxEdgeOrOpts === null) {
      delete this.#opts[keys.maxEdge]
      delete this.#opts[keys.maxWidth]
      delete this.#opts[keys.maxHeight]
      delete this.#opts[keys.maxResolution]
      return this
    }
    if (typeof maxEdgeOrOpts === "object") {
      if (maxEdgeOrOpts.maxEdge === undefined) delete this.#opts[keys.maxEdge]
      else this.#opts[keys.maxEdge] = maxEdgeOrOpts.maxEdge
      if (maxEdgeOrOpts.maxWidth === undefined) delete this.#opts[keys.maxWidth]
      else this.#opts[keys.maxWidth] = maxEdgeOrOpts.maxWidth
      if (maxEdgeOrOpts.maxHeight === undefined) delete this.#opts[keys.maxHeight]
      else this.#opts[keys.maxHeight] = maxEdgeOrOpts.maxHeight
      if (maxEdgeOrOpts.maxResolution === undefined) delete this.#opts[keys.maxResolution]
      else this.#opts[keys.maxResolution] = maxEdgeOrOpts.maxResolution
    } else {
      this.#opts[keys.maxEdge] = maxEdgeOrOpts
      delete this.#opts[keys.maxWidth]
      delete this.#opts[keys.maxHeight]
      delete this.#opts[keys.maxResolution]
    }
    const active =
      this.#opts[keys.maxEdge] !== undefined ||
      this.#opts[keys.maxWidth] !== undefined ||
      this.#opts[keys.maxHeight] !== undefined ||
      this.#opts[keys.maxResolution] !== undefined
    if (active) this.#ensureProcessMode()
    return this
  }

  resizeBefore(
    maxEdgeOrOpts:
      | number
      | string
      | {
          maxEdge?: number | string
          maxWidth?: number
          maxHeight?: number
          maxResolution?: number | string
        }
      | null
      | undefined,
  ): this {
    return this.#applyResize(maxEdgeOrOpts, {
      maxEdge: "maxEdge",
      maxWidth: "maxWidth",
      maxHeight: "maxHeight",
      maxResolution: "maxResolution",
    })
  }

  resizeAfter(
    maxEdgeOrOpts:
      | number
      | string
      | {
          maxEdge?: number | string
          maxWidth?: number
          maxHeight?: number
          maxResolution?: number | string
        }
      | null
      | undefined,
  ): this {
    return this.#applyResize(maxEdgeOrOpts, {
      maxEdge: "postMaxEdge",
      maxWidth: "postMaxWidth",
      maxHeight: "postMaxHeight",
      maxResolution: "postMaxResolution",
    })
  }

  resize(
    maxEdgeOrOpts:
      | number
      | string
      | {
          maxEdge?: number | string
          maxWidth?: number
          maxHeight?: number
          maxResolution?: number | string
        }
      | null
      | undefined,
  ): this {
    return this.resizeBefore(maxEdgeOrOpts)
  }

  exposure(stops: number): this {
    this.#opts.exposure = stops
    this.#ensureProcessMode()
    return this
  }

  /**
   * Adjust linear-light luminance-preserving saturation (0..4; 1 = unchanged, 0 = grayscale).
   */
  saturation(factor: number): this {
    this.#opts.saturation = factor
    this.#ensureProcessMode()
    return this
  }

  toneMap(opts: boolean | ToneMapOptions = true): this {
    if (opts === false) {
      this.#opts.sdrToneMap = false
      return this
    }
    this.#opts.sdrToneMap = true
    this.#ensureProcessMode()
    if (opts && typeof opts === "object") {
      if (opts.mapper !== undefined) this.#opts.sdrToneMapper = opts.mapper
      if (opts.colorMapping !== undefined) this.#opts.sdrColorMapping = opts.colorMapping
      if (opts.shadows !== undefined) this.#opts.sdrShadows = opts.shadows
      if (opts.midtones !== undefined) this.#opts.sdrMidtones = opts.midtones
      if (opts.highlights !== undefined) this.#opts.sdrHighlights = opts.highlights
      if (opts.shoulder !== undefined) this.#opts.sdrShoulder = opts.shoulder
      if (opts.hdrRangeNits !== undefined) this.#opts.sdrHdrRangeNits = opts.hdrRangeNits
      if (opts.autoToneCurve !== undefined) this.#opts.sdrAutoToneCurve = opts.autoToneCurve
      if (opts.autoHdrRange !== undefined) this.#opts.sdrAutoHdrRange = opts.autoHdrRange
    }
    return this
  }

  colorSpace(cs: ExportColorSpace): this {
    this.#opts.exportColorSpace = cs
    return this
  }

  srgbClamp(enabled = true): this {
    this.#opts.srgbClamp = Boolean(enabled)
    if (enabled) this.#ensureProcessMode()
    return this
  }

  extendedBt2020(enabled = true): this {
    this.#opts.extendedBt2020 = Boolean(enabled)
    if (!enabled) this.#ensureProcessMode()
    return this
  }

  convertGamut(enabled = true): this {
    this.#opts.convertGamut = Boolean(enabled)
    return this
  }

  flatten(background: "white" | "black" = "black"): this {
    if (background === "white") {
      this.#opts.transparencyBackground = "white-remove-alpha"
    } else if (background === "black") {
      this.#opts.transparencyBackground = "black-remove-alpha"
    } else {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        `Invalid flatten background: ${String(background)}`,
      )
    }
    this.#ensureProcessMode()
    return this
  }

  transparencyBackground(bg: TransparencyBackground): this {
    this.#opts.transparencyBackground = bg
    return this
  }

  keepExif(enabled = true): this {
    this.#opts.keepExif = Boolean(enabled)
    return this
  }

  jpegTranscoding(enabled = true, options?: { fallback?: boolean }): this {
    this.#opts.jpegTranscoding = Boolean(enabled)
    if (options?.fallback !== undefined) {
      this.#opts.jpegTranscodingFallback = Boolean(options.fallback)
    }
    return this
  }

  raw(rawOpts: RawControls = {}): this {
    const prevRaw =
      this.#opts.raw && typeof this.#opts.raw === "object"
        ? (this.#opts.raw as Record<string, unknown>)
        : {}
    this.#opts.raw = { ...prevRaw, ...rawOpts }
    this.#ensureProcessMode()
    return this
  }

  gainMap(gmOpts: GainMapConfig = {}): this {
    const { reconstruction, ...rest } = gmOpts
    if (reconstruction !== undefined) {
      this.#opts.gainMapReconstruction = reconstruction
    }
    if (Object.keys(rest).length > 0) {
      const prevGm =
        this.#opts.gainMap && typeof this.#opts.gainMap === "object"
          ? (this.#opts.gainMap as Record<string, unknown>)
          : {}
      this.#opts.gainMap = { ...prevGm, ...rest }
      this.#ensureProcessMode()
    }
    return this
  }

  threads(n: number): this {
    this.#opts.threads = n
    return this
  }

  options(rawOpts: Record<string, unknown> = {}): this {
    if (rawOpts.mode !== undefined) {
      this.#modeExplicit = true
    }
    Object.assign(this.#opts, rawOpts)
    return this
  }

  avif(opts: AvifOptions = {}): this {
    const mapped = mapAvif(opts)
    Object.assign(this.#opts, mapped.opts)
    if (mapped.requiresProcess) this.#ensureProcessMode()
    return this
  }

  jxl(opts: JxlOptions = {}): this {
    const mapped = mapJxl(opts)
    Object.assign(this.#opts, mapped.opts)
    if (mapped.requiresProcess) this.#ensureProcessMode()
    return this
  }

  jpeg(opts: JpegOptions = {}): this {
    const mapped = mapJpeg(opts)
    Object.assign(this.#opts, mapped.opts)
    if (mapped.requiresProcess) this.#ensureProcessMode()
    return this
  }

  png(opts: PngOptions = {}): this {
    const mapped = mapPng(opts)
    Object.assign(this.#opts, mapped.opts)
    if (mapped.requiresProcess) this.#ensureProcessMode()
    return this
  }

  webp(opts: WebpOptions = {}): this {
    const mapped = mapWebp(opts)
    Object.assign(this.#opts, mapped.opts)
    if (mapped.requiresProcess) this.#ensureProcessMode()
    return this
  }

  clone(): CorePipeline<TBytes> {
    const CloneCtor = CorePipeline as unknown as {
      new (
        token: symbol,
        runtime: PipelineRuntime<TBytes>,
        state: InternalPipelineState<TBytes>,
      ): CorePipeline<TBytes>
    }
    return new CloneCtor(CLONE_SYMBOL, this.#runtime, this.createCloneState())
  }

  async metadata(): Promise<ImageInfo> {
    return runWithConcurrency(async () => {
      try {
        const bytes = await this.#source.getBytes()
        const json = await this.#runtime.backend.inspectBytes(bytes)
        return JSON.parse(json) as ImageInfo
      } catch (e: unknown) {
        throw normalizeError(e)
      }
    })
  }

  async preview({
    maxEdge = 384,
    signal,
  }: { maxEdge?: number; signal?: AbortSignal } = {}): Promise<PreviewResult<TBytes>> {
    return runWithConcurrency(() =>
      this.#runtime.withAbortSignal(signal, async (token) => {
        const bytes = await this.#source.getBytes()
        const res = await this.#runtime.backend.previewBytes(bytes, maxEdge, token)
        const meta = JSON.parse(res.metaJson) as {
          width: number
          height: number
          source: ImageInfo
        }
        return {
          width: meta.width,
          height: meta.height,
          rgba: res.data,
          source: meta.source,
        }
      }),
    )
  }

  toBuffer(): Promise<TBytes>
  toBuffer(options: { resolveWithObject?: false; signal?: AbortSignal }): Promise<TBytes>
  toBuffer(options: {
    resolveWithObject: true
    signal?: AbortSignal
  }): Promise<ToBufferResult<TBytes>>
  toBuffer(options?: ToBufferOptions): Promise<TBytes | ToBufferResult<TBytes>>
  async toBuffer({ resolveWithObject = false, signal }: ToBufferOptions = {}): Promise<
    TBytes | ToBufferResult<TBytes>
  > {
    const finalOpts = this.buildFinalOptions()
    const optionsJson = JSON.stringify(finalOpts)
    const useSession = this.#animatedMode || this.#isShared

    const result = await runWithConcurrency(() =>
      this.#runtime.withAbortSignal(signal, async (token) => {
        const res = useSession
          ? await this.#source.runExclusive((handle) =>
              this.#animatedMode
                ? this.#runtime.backend.sessionConvertAnimationBytes(handle, optionsJson, token)
                : this.#runtime.backend.sessionConvertBytes(handle, optionsJson, token),
            )
          : await this.#runtime.backend.convertBytes(
              await this.#source.getBytes(),
              optionsJson,
              token,
            )

        const info = JSON.parse(res.metaJson) as ConvertMeta
        return { data: res.data, info }
      }),
    )

    return resolveWithObject ? result : result.data
  }

  close(): void {
    this.#source.close()
  }

  [Symbol.dispose](): void {
    this.close()
  }
}
