const DB_NAME = "jxrc-demo"
const DB_VERSION = 2
const FILES_STORE = "files"
const HANDLES_STORE = "handles"
const OUTPUT_DIR_KEY = "output-dir"
const PREFS_KEY = "jxrc-demo:prefs"

export interface StoredImageRecord {
  id: string
  name: string
  size: number
  width: number | null
  height: number | null
  isHdr: boolean
  hasGainMap: boolean
  tooLarge: boolean
  bytes: Blob
  previewBlob: Blob | null
  createdAt: number
}

export interface DemoPreferences {
  selectedTargets?: string[]
  maxEdge?: number
  keepExif?: boolean
  lang?: "ko" | "en"
}

let dbPromise: Promise<IDBDatabase> | null = null

function openDb(): Promise<IDBDatabase> {
  if (dbPromise) return dbPromise
  dbPromise = new Promise((resolve, reject) => {
    if (typeof indexedDB === "undefined") {
      reject(new Error("IndexedDB를 사용할 수 없습니다."))
      return
    }
    const request = indexedDB.open(DB_NAME, DB_VERSION)
    request.onupgradeneeded = () => {
      const db = request.result
      if (!db.objectStoreNames.contains(FILES_STORE)) {
        db.createObjectStore(FILES_STORE, { keyPath: "id" })
      }
      if (!db.objectStoreNames.contains(HANDLES_STORE)) {
        db.createObjectStore(HANDLES_STORE)
      }
    }
    request.onsuccess = () => resolve(request.result)
    request.onerror = () => {
      dbPromise = null
      reject(request.error ?? new Error("IndexedDB 열기에 실패했습니다."))
    }
  })
  return dbPromise
}

function waitForTx(tx: IDBTransaction): Promise<void> {
  return new Promise((resolve, reject) => {
    tx.oncomplete = () => resolve()
    tx.onerror = () => reject(tx.error ?? new Error("IndexedDB 트랜잭션 오류"))
    tx.onabort = () => reject(tx.error ?? new Error("IndexedDB 트랜잭션 중단"))
  })
}

export async function saveStoredImage(
  record: StoredImageRecord,
): Promise<void> {
  const db = await openDb()
  const tx = db.transaction(FILES_STORE, "readwrite")
  tx.objectStore(FILES_STORE).put(record)
  await waitForTx(tx)
}

export async function loadStoredImages(): Promise<StoredImageRecord[]> {
  const db = await openDb()
  return new Promise((resolve, reject) => {
    const tx = db.transaction(FILES_STORE, "readonly")
    const req = tx.objectStore(FILES_STORE).getAll()
    req.onsuccess = () => {
      const rows = Array.isArray(req.result)
        ? (req.result as StoredImageRecord[])
        : []
      rows.sort((a, b) => a.createdAt - b.createdAt)
      resolve(rows)
    }
    req.onerror = () =>
      reject(req.error ?? new Error("저장된 목록을 불러오지 못했습니다."))
  })
}

export async function deleteStoredImage(id: string): Promise<void> {
  const db = await openDb()
  const tx = db.transaction(FILES_STORE, "readwrite")
  tx.objectStore(FILES_STORE).delete(id)
  await waitForTx(tx)
}

export async function clearStoredImages(): Promise<void> {
  const db = await openDb()
  const tx = db.transaction(FILES_STORE, "readwrite")
  tx.objectStore(FILES_STORE).clear()
  await waitForTx(tx)
}

export async function saveOutputDirHandle(
  handle: FileSystemDirectoryHandle,
): Promise<void> {
  const db = await openDb()
  const tx = db.transaction(HANDLES_STORE, "readwrite")
  tx.objectStore(HANDLES_STORE).put(handle, OUTPUT_DIR_KEY)
  await waitForTx(tx)
}

export async function loadOutputDirHandle(): Promise<FileSystemDirectoryHandle | null> {
  const db = await openDb()
  return new Promise((resolve, reject) => {
    const tx = db.transaction(HANDLES_STORE, "readonly")
    const req = tx.objectStore(HANDLES_STORE).get(OUTPUT_DIR_KEY)
    req.onsuccess = () =>
      resolve((req.result as FileSystemDirectoryHandle | undefined) ?? null)
    req.onerror = () =>
      reject(req.error ?? new Error("저장된 폴더를 불러오지 못했습니다."))
  })
}

export async function clearOutputDirHandle(): Promise<void> {
  const db = await openDb()
  const tx = db.transaction(HANDLES_STORE, "readwrite")
  tx.objectStore(HANDLES_STORE).delete(OUTPUT_DIR_KEY)
  await waitForTx(tx)
}

export function loadPreferences(): DemoPreferences {
  try {
    const raw = localStorage.getItem(PREFS_KEY)
    if (!raw) return {}
    const parsed = JSON.parse(raw) as unknown
    if (!parsed || typeof parsed !== "object") return {}
    return parsed as DemoPreferences
  } catch {
    return {}
  }
}

export function savePreferences(prefs: DemoPreferences): void {
  try {
    localStorage.setItem(PREFS_KEY, JSON.stringify(prefs))
  } catch {
    // Ignore storage quota / privacy mode errors
  }
}
