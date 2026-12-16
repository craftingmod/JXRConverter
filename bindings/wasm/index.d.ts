export interface WasmConvertResult {
  data: Uint8Array
  info: Record<string, unknown>
}

export interface WasmSession {
  convert(options?: Record<string, unknown>): WasmConvertResult
  convertAnimation(options?: Record<string, unknown>): WasmConvertResult
  close(): void
}

export interface WasmConverter {
  readonly version: string
  readonly abiVersion: number
  createSession(input: Uint8Array): WasmSession
  inspect(input: Uint8Array): Record<string, unknown>
  preview(input: Uint8Array, maxEdge?: number): WasmConvertResult
  convert(input: Uint8Array, options?: Record<string, unknown>): WasmConvertResult
  convertAnimation(input: Uint8Array, options?: Record<string, unknown>): WasmConvertResult
  close(): void
}

export function createConverter(): Promise<WasmConverter>
