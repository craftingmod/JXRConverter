export class JxrcError extends Error {
  constructor(code, message, cause) {
    super(message || 'Unknown JXRConverter error', cause ? { cause } : undefined);
    this.name = code === 'JXRC_ERR_CANCELLED' ? 'AbortError' : 'JxrcError';
    this.code = code || 'JXRC_ERR_INTERNAL';
  }
}

export function normalizeError(err) {
  if (err instanceof JxrcError) return err;
  if (err && typeof err === 'object') {
    const code = typeof err.code === 'string' ? err.code : 'JXRC_ERR_INTERNAL';
    const message = typeof err.message === 'string' ? err.message : String(err);
    return new JxrcError(code, message, err);
  }
  return new JxrcError('JXRC_ERR_INTERNAL', String(err));
}
