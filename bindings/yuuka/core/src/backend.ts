export interface EngineBufferResult<TBytes extends Uint8Array = Uint8Array> {
  metaJson: string
  data: TBytes
}

export interface EngineBackend<TBytes extends Uint8Array = Uint8Array> {
  version(): string
  abiVersion(): number
  createCancelToken(): unknown
  cancelToken(token: unknown): void
  inspectBytes(input: Uint8Array): Promise<string>
  previewBytes(
    input: Uint8Array,
    maxEdge: number,
    token: unknown,
  ): Promise<EngineBufferResult<TBytes>>
  convertBytes(
    input: Uint8Array,
    optionsJson: string | null,
    token: unknown,
  ): Promise<EngineBufferResult<TBytes>>
  convertFile?(inputPath: string, outputPath: string, optionsJson: string | null): Promise<string>
  sessionCreateBytes(input: Uint8Array): Promise<unknown>
  sessionConvertBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<EngineBufferResult<TBytes>>
  sessionConvertAnimationBytes(
    handle: unknown,
    optionsJson: string | null,
    token: unknown,
  ): Promise<EngineBufferResult<TBytes>>
  sessionDestroy(handle: unknown): void
}

export interface PipelineRuntime<TBytes extends Uint8Array = Uint8Array> {
  backend: EngineBackend<TBytes>
  withAbortSignal<T>(
    signal: AbortSignal | undefined,
    fn: (token: unknown) => Promise<T>,
  ): Promise<T>
  readInputFile?: (path: string) => Promise<Uint8Array>
}
