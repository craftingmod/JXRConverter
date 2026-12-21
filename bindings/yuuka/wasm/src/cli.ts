#!/usr/bin/env node
import { existsSync } from "node:fs"
import { readFile, writeFile } from "node:fs/promises"
import { parseArgs } from "node:util"

type WasmConverter = {
  readonly version: string
  convert(
    input: Uint8Array,
    options?: Record<string, unknown>,
  ): {
    data: Uint8Array
    info: Record<string, unknown>
  }
  convertAnimation(
    input: Uint8Array,
    options?: Record<string, unknown>,
  ): {
    data: Uint8Array
    info: Record<string, unknown>
  }
  close(): void
}

async function loadConverter(): Promise<WasmConverter> {
  const wasm32 = new URL("./wasm32/index.mjs", import.meta.url)
  const wasm64 = new URL("./wasm64/index.mjs", import.meta.url)
  const entry = existsSync(wasm32) ? wasm32 : wasm64
  const mod = (await import(entry.href)) as {
    createConverter: () => Promise<WasmConverter>
  }
  return mod.createConverter()
}

function printHelp(version: string): void {
  console.log(`jxrconvert ${version} (Wasm) - JXRConverter CLI for Node.js
Usage: jxrconvert INPUT OUTPUT [OPTIONS]
Options:
  --target TARGET               avif, avif-pq, avif-gainmap, avif-hlg, jxl, jxl-pq,
                                jxl-gainmap, jxl-hlg, jxl-linear, jxl-scrgb, jpeg,
                                jpeg-gainmap, png, png-hdr, png-hlg, webp (default: avif-pq)
  --mode preserve|process       Default: process
  --preset lossless|high|medium|low|custom  Default: high
  --quality 1..100              JPEG/AVIF/WebP quality (selects custom preset)
  --jxl-distance 0..3           JXL distance (selects custom preset)
  --jxl-effort 1..10            JXL encoder effort (selects custom preset)
  --avif-depth 8|10|12          AVIF maximum bit depth (selects custom preset)
  --avif-speed 0..10            AVIF encoder speed (default: 6)
  --avif-chroma 444|420|422     AVIF color subsampling
  --png-depth 8|16              PNG bit depth
  --no-auto-bit-depth           Use selected PNG depth rather than source depth
  --threads N                   Per-conversion thread budget (0 = automatic)
  --keep-exif                   Keep source EXIF where supported
  --animated                    Convert animated input to animated output
  --overwrite                   Overwrite existing output file
  --max-edge PIXELS|WxH         Limit edge(s) without upscaling (0 = unlimited)
  --max-resolution PIXELS|NMP   Limit total pixels (e.g. 2000000 or 12MP; 0 = unlimited)
  --sdr-tone-map                Map HDR highlights into SDR outputs
  --sdr-tone-mapper NAME        skiv-custom|skiv-manual|skiv|mpcvr|logarithmic|extended-reinhard|reinhard
  --export-color-space SPACE    auto|preserve|srgb|display-p3|bt2020
  --exposure STOPS              Linear-light exposure adjustment (-3..3)
  --version                     Print engine version
  --help                        Show this help`)
}

function intArg(name: string, raw: string | undefined): number | undefined {
  if (raw === undefined) return undefined
  const n = Number(raw)
  if (!Number.isInteger(n)) throw new Error(`Invalid integer for --${name}: ${raw}`)
  return n
}

function numArg(name: string, raw: string | undefined): number | undefined {
  if (raw === undefined) return undefined
  const n = Number(raw)
  if (!Number.isFinite(n)) throw new Error(`Invalid number for --${name}: ${raw}`)
  return n
}

async function main(): Promise<void> {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      help: { type: "boolean", default: false },
      version: { type: "boolean", default: false },
      target: { type: "string", default: "avif-pq" },
      mode: { type: "string", default: "process" },
      preset: { type: "string" },
      quality: { type: "string" },
      "jxl-distance": { type: "string" },
      "jxl-effort": { type: "string" },
      "avif-depth": { type: "string" },
      "avif-speed": { type: "string" },
      "avif-chroma": { type: "string" },
      "png-depth": { type: "string" },
      "no-auto-bit-depth": { type: "boolean", default: false },
      threads: { type: "string", default: "0" },
      "keep-exif": { type: "boolean", default: false },
      animated: { type: "boolean", default: false },
      overwrite: { type: "boolean", default: false },
      "max-edge": { type: "string" },
      "max-resolution": { type: "string" },
      "sdr-tone-map": { type: "boolean", default: false },
      "sdr-tone-mapper": { type: "string" },
      "export-color-space": { type: "string" },
      exposure: { type: "string" },
    },
  })

  if (values.help || values.version) {
    const converter = await loadConverter()
    try {
      if (values.version) console.log(converter.version)
      else printHelp(converter.version)
    } finally {
      converter.close()
    }
    return
  }

  const [inputPath, outputPath] = positionals
  if (!inputPath || !outputPath) {
    printHelp("wasm")
    process.exitCode = 2
    return
  }

  if (!values.overwrite && existsSync(outputPath)) {
    console.log(`Skipped existing output: ${outputPath}`)
    return
  }

  const quality: Record<string, unknown> = {}
  const codecQuality = intArg("quality", values.quality)
  const jxlDistance = numArg("jxl-distance", values["jxl-distance"])
  const jxlEffort = intArg("jxl-effort", values["jxl-effort"])
  const avifDepth = intArg("avif-depth", values["avif-depth"])
  const avifSpeed = intArg("avif-speed", values["avif-speed"])
  const pngDepth = intArg("png-depth", values["png-depth"])
  if (values.preset) quality.preset = values.preset
  if (codecQuality !== undefined) quality.quality = codecQuality
  if (jxlDistance !== undefined) quality.jxlDistance = jxlDistance
  if (jxlEffort !== undefined) quality.jxlEffort = jxlEffort
  if (avifDepth !== undefined) quality.avifDepth = avifDepth
  if (avifSpeed !== undefined) quality.avifSpeed = avifSpeed
  if (values["avif-chroma"]) quality.avifChroma = values["avif-chroma"]
  if (pngDepth !== undefined) quality.pngDepth = pngDepth
  if (values["no-auto-bit-depth"]) quality.autoBitDepth = false

  const options: Record<string, unknown> = {
    target: values.target,
    mode: values.mode,
    threads: intArg("threads", values.threads) ?? 0,
  }
  if (Object.keys(quality).length > 0) options.quality = quality
  if (values["keep-exif"]) options.keepExif = true
  if (values["sdr-tone-map"]) options.sdrToneMap = true
  if (values["sdr-tone-mapper"]) options.sdrToneMapper = values["sdr-tone-mapper"]
  if (values["export-color-space"]) options.exportColorSpace = values["export-color-space"]
  if (values["max-edge"] !== undefined) options.maxEdge = values["max-edge"]
  if (values["max-resolution"] !== undefined) options.maxResolution = values["max-resolution"]
  const exposure = numArg("exposure", values.exposure)
  if (exposure !== undefined) options.exposure = exposure

  const input = await readFile(inputPath)
  const converter = await loadConverter()
  try {
    const result = values.animated
      ? converter.convertAnimation(input, options)
      : converter.convert(input, options)
    await writeFile(outputPath, result.data)
    console.log(
      `${result.info.width}x${result.info.height} ${result.info.encoding} -> ${outputPath}`,
    )
  } finally {
    converter.close()
  }
}

main().catch((err: unknown) => {
  const message = err instanceof Error ? err.message : String(err)
  console.error(`Conversion failed: ${message}`)
  process.exitCode = 1
})
