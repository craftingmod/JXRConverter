export type Lang = "ko" | "en"

export interface Messages {
  subtitle: string
  clearList: string
  addImages: string
  isolationWarnBefore: string
  isolationWarnOr: string
  isolationWarnAfter: string
  dropTitle: string
  dropHint: string
  dragOverlay: string
  loadingThumb: string
  tooLargeThumb: string
  noPreview: string
  removeLabel: (name: string) => string
  analyzing: string
  converting: string
  convertingProgress: (done: number, total: number) => string
  convertingFormat: (name: string, idx: number, total: number) => string
  partialFailure: (details: string) => string
  conversionFailed: string
  savedToDirTooltip: (fileName: string, size: string, ms: number) => string
  formatsTitle: string
  clearSelection: string
  collapse: string
  hdrExtras: string
  sizeLimit: string
  original: string
  keepExif: string
  largeImageNote: string
  changeDirTooltip: (name: string) => string
  releaseDir: string
  pickDir: string
  summaryEmpty: string
  summaryNoFormat: string
  summaryReady: (images: number, formats: number, outputs: number) => string
  convertingButton: (done: number, total: number) => string
  startConvert: string
  downloadFile: string
  downloadZip: (count: number) => string
  footerMobile: string
  footerErrors: string
  footerPoweredBy: string
  footerDisclaimer: string
  footerLogoDisclaimer: string
  clientNotReady: string
  dirPermissionDenied: string
  hintGainMapCompat: string
  hintToneMap: string
  variantSdrSource: string
  variantGainMap: string
  variantSdr: string
  variantPq: string
  variantHlg: string
  variantLinearHdr: string
  variantScRgbHdr: string
}

const KO: Messages = {
  subtitle: "브라우저 로컬 HDR 이미지 변환",
  clearList: "목록 비우기",
  addImages: "이미지 추가",
  isolationWarnBefore:
    "Cross-Origin Isolation 헤더(COOP/COEP)가 비활성화되어 변환 엔진이 동작하지 않을 수 있습니다.",
  isolationWarnOr: "또는",
  isolationWarnAfter: "가 적용된 환경에서 열어 주세요.",
  dropTitle: "이미지를 여기에 끌어다 놓거나 클릭해서 추가",
  dropHint: "JXR · AVIF · JXL · HEIF · PNG · JPEG · WebP · EXR · HDR · RAW",
  dragOverlay: "여기에 놓아 이미지를 추가하세요",
  loadingThumb: "불러오는 중…",
  tooLargeThumb: "고해상도 (미리보기 생략)",
  noPreview: "미리보기 없음",
  removeLabel: (name) => `${name} 제거`,
  analyzing: "분석 중…",
  converting: "변환 중…",
  convertingProgress: (done, total) => `변환 중 (${done}/${total})`,
  convertingFormat: (name, idx, total) => `${name} 변환 중 (${idx}/${total})`,
  partialFailure: (details) => `일부 실패: ${details}`,
  conversionFailed: "변환에 실패했습니다.",
  savedToDirTooltip: (fileName, size, ms) =>
    `폴더에 저장됨: ${fileName} (${size}, ${ms}ms)`,
  formatsTitle: "변환 포맷",
  clearSelection: "선택 해제",
  collapse: "접기",
  hdrExtras: "HDR",
  sizeLimit: "크기 제한 (선택)",
  original: "원본",
  keepExif: "EXIF 보존",
  largeImageNote:
    "50 MP 초과 이미지가 있어 브라우저 메모리 보호를 위해 리사이즈를 권장합니다.",
  changeDirTooltip: (name) => `출력 폴더 변경 (${name})`,
  releaseDir: "해제",
  pickDir: "폴더에 직접 저장 (선택)",
  summaryEmpty: "이미지를 추가해 주세요",
  summaryNoFormat: "포맷을 1개 이상 선택해 주세요",
  summaryReady: (images, formats, outputs) =>
    `이미지 ${images}장 × 포맷 ${formats}개 = ${outputs}개 파일`,
  convertingButton: (done, total) => `변환 중… (${done}/${total})`,
  startConvert: "변환 시작",
  downloadFile: "파일 다운로드",
  downloadZip: (count) => `ZIP 다운로드 (${count}개)`,
  footerMobile:
    "모바일 환경에서는 메모리 제한으로 인해 고해상도 사진 처리 시 오류가 발생할 수 있습니다.",
  footerErrors:
    "이미지 형식이나 브라우저 환경에 따라 변환 오류가 생길 수 있습니다.",
  footerPoweredBy: "Powered by",
  footerDisclaimer:
    "비공식 웹 데모이며 JXRConverter upstream 프로젝트의 허락을 받지 않은 개인 fork 입니다.",
  footerLogoDisclaimer:
    "아이콘 이미지의 권리는 원저작권자(Blue Archive / NEXON Games)에 있으며, 비상업적 데모 목적으로만 사용됩니다.",
  clientNotReady: "클라이언트가 준비되지 않았습니다.",
  dirPermissionDenied: "선택한 폴더의 쓰기 권한이 허용되지 않았습니다.",
  hintGainMapCompat: "HDR 호환",
  hintToneMap: "톤매핑",
  variantSdrSource: "SDR / source",
  variantGainMap: "Gain Map",
  variantSdr: "SDR",
  variantPq: "PQ (HDR)",
  variantHlg: "HLG (HDR)",
  variantLinearHdr: "Linear HDR",
  variantScRgbHdr: "scRGB HDR",
}

const EN: Messages = {
  subtitle: "Local browser HDR image conversion",
  clearList: "Clear list",
  addImages: "Add images",
  isolationWarnBefore:
    "Cross-Origin Isolation (COOP/COEP) is disabled, so the converter engine may not run.",
  isolationWarnOr: "or an environment with",
  isolationWarnAfter: "applied.",
  dropTitle: "Drop images here or click to add",
  dropHint: "JXR · AVIF · JXL · HEIF · PNG · JPEG · WebP · EXR · HDR · RAW",
  dragOverlay: "Drop to add images",
  loadingThumb: "Loading…",
  tooLargeThumb: "High-res (preview skipped)",
  noPreview: "No preview",
  removeLabel: (name) => `Remove ${name}`,
  analyzing: "Analyzing…",
  converting: "Converting…",
  convertingProgress: (done, total) => `Converting (${done}/${total})`,
  convertingFormat: (name, idx, total) =>
    `Converting ${name} (${idx}/${total})`,
  partialFailure: (details) => `Partial failure: ${details}`,
  conversionFailed: "Conversion failed.",
  savedToDirTooltip: (fileName, size, ms) =>
    `Saved to folder: ${fileName} (${size}, ${ms}ms)`,
  formatsTitle: "Output formats",
  clearSelection: "Clear",
  collapse: "Hide",
  hdrExtras: "HDR",
  sizeLimit: "Max size (optional)",
  original: "Original",
  keepExif: "Keep EXIF",
  largeImageNote:
    "Images over 50 MP detected. Resizing is recommended to avoid browser memory limits.",
  changeDirTooltip: (name) => `Change output folder (${name})`,
  releaseDir: "Clear",
  pickDir: "Save directly to folder (optional)",
  summaryEmpty: "Add images to get started",
  summaryNoFormat: "Select at least 1 format",
  summaryReady: (images, formats, outputs) =>
    `${images} ${images === 1 ? "image" : "images"} × ${formats} ${formats === 1 ? "format" : "formats"} = ${outputs} ${outputs === 1 ? "file" : "files"}`,
  convertingButton: (done, total) => `Converting… (${done}/${total})`,
  startConvert: "Convert",
  downloadFile: "Download file",
  downloadZip: (count) => `Download ZIP (${count})`,
  footerMobile:
    "On mobile devices, memory limits may cause errors with high-resolution images.",
  footerErrors:
    "Conversion errors may occur depending on the image format or browser environment.",
  footerPoweredBy: "Powered by",
  footerDisclaimer:
    "Unofficial web demo — a personal fork without permission from the upstream JXRConverter project.",
  footerLogoDisclaimer:
    "Icon artwork belongs to its copyright holders (Blue Archive / NEXON Games) and is used solely for non-commercial demo purposes.",
  clientNotReady: "Client is not ready.",
  dirPermissionDenied: "Write permission for the selected folder was denied.",
  hintGainMapCompat: "HDR compat",
  hintToneMap: "Tone-mapped",
  variantSdrSource: "SDR / source",
  variantGainMap: "Gain Map",
  variantSdr: "SDR",
  variantPq: "PQ (HDR)",
  variantHlg: "HLG (HDR)",
  variantLinearHdr: "Linear HDR",
  variantScRgbHdr: "scRGB HDR",
}

export const MESSAGES: Record<Lang, Messages> = { ko: KO, en: EN }

export function detectLang(): Lang {
  if (typeof navigator !== "undefined") {
    const langs = navigator.languages?.length
      ? navigator.languages
      : [navigator.language]
    for (const l of langs) {
      if (l?.toLowerCase().startsWith("ko")) return "ko"
    }
  }
  return "en"
}
