export class JxrcError extends Error {
  code: string;

  constructor(code: string, message?: string, cause?: unknown) {
    super(
      message || "Unknown JXRConverter error",
      cause !== undefined ? { cause } : undefined,
    );
    this.name = code === "JXRC_ERR_CANCELLED" ? "AbortError" : "JxrcError";
    this.code = code || "JXRC_ERR_INTERNAL";
  }
}

export function normalizeError(err: unknown): JxrcError {
  if (err instanceof JxrcError) return err;
  if (err && typeof err === "object") {
    const record = err as { code?: unknown; message?: unknown };
    const code =
      typeof record.code === "string" ? record.code : "JXRC_ERR_INTERNAL";
    const message =
      typeof record.message === "string" ? record.message : String(err);
    return new JxrcError(code, message, err);
  }
  return new JxrcError("JXRC_ERR_INTERNAL", String(err));
}
