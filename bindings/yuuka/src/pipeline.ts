import { existsSync } from "node:fs"
import { readFile, rename, stat, unlink, writeFile } from "node:fs/promises"
import { dirname, join } from "node:path"
import {
  CLONE_SYMBOL,
  CorePipeline,
  JxrcError,
  normalizeError,
  runWithConcurrency,
  type ConvertMeta,
  type InternalPipelineState,
  type PipelineRuntime,
  type ToFileOptions,
} from "../core/dist/index.js"
import { backend, withAbortSignal } from "./native.js"

const nodeRuntime: PipelineRuntime<Buffer> = {
  backend,
  withAbortSignal,
  readInputFile: readFile,
}

export class YuukaPipeline extends CorePipeline<Buffer> {
  constructor(input: string | Uint8Array, ...rest: unknown[]) {
    if ((input as unknown) === CLONE_SYMBOL) {
      super(input, nodeRuntime, rest[0] as InternalPipelineState<Buffer>)
    } else {
      super(input, nodeRuntime)
    }
  }

  override clone(): YuukaPipeline {
    const CloneCtor = YuukaPipeline as unknown as {
      new (token: symbol, state: InternalPipelineState<Buffer>): YuukaPipeline
    }
    return new CloneCtor(CLONE_SYMBOL, this.createCloneState())
  }

  async toFile(
    outputPath: string,
    { overwrite = true, signal }: ToFileOptions = {},
  ): Promise<ConvertMeta> {
    if (typeof outputPath !== "string" || outputPath.length === 0) {
      throw new JxrcError("JXRC_ERR_INVALID_ARG", "outputPath must be a non-empty string")
    }

    const inputPath = this.getSourceInputPath()
    const convertFile = this.getBackend().convertFile
    if (
      convertFile &&
      inputPath &&
      !this.isShared() &&
      !this.isAnimatedMode() &&
      !signal
    ) {
      const finalOpts = this.buildFinalOptions()
      finalOpts.overwrite = Boolean(overwrite)
      const optionsJson = JSON.stringify(finalOpts)
      return runWithConcurrency(async () => {
        try {
          const metaJson = await convertFile(inputPath, outputPath, optionsJson)
          return JSON.parse(metaJson) as ConvertMeta
        } catch (e: unknown) {
          throw normalizeError(e)
        }
      })
    }

    if (!convertFile && inputPath && existsSync(outputPath)) {
      const [input, output] = await Promise.all([
        stat(inputPath, { bigint: true }),
        stat(outputPath, { bigint: true }),
      ]).catch((error) => {
        throw normalizeError(error)
      })
      if (input.dev === output.dev && input.ino === output.ino) {
        throw new JxrcError("JXRC_ERR_INVALID_ARG", "Input and output refer to the same file")
      }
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
      }
    }

    const { data, info } = await this.toBuffer({
      resolveWithObject: true,
      signal,
    })
    const tmpPath = join(
      dirname(outputPath),
      `.yuuka-${process.pid}-${Date.now()}-${Math.random().toString(36).slice(2)}.tmp`,
    )
    try {
      await writeFile(tmpPath, data)
      try {
        await rename(tmpPath, outputPath)
      } catch (err: unknown) {
        const code = err && typeof err === "object" ? (err as { code?: unknown }).code : undefined
        if (overwrite && (code === "EEXIST" || code === "EPERM")) {
          await unlink(outputPath).catch(() => {})
          await rename(tmpPath, outputPath)
        } else {
          throw err
        }
      }
      return info
    } catch (err: unknown) {
      await unlink(tmpPath).catch(() => {})
      throw normalizeError(err)
    }
  }
}
