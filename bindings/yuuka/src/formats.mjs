import { JxrcError } from './errors.mjs';

function applyCommonQuality(out, opts) {
  if (opts.preset !== undefined) out.preset = opts.preset;
  if (opts.quality !== undefined) out.quality = opts.quality;
  if (opts.downsizeGainmap !== undefined) out.downsizeGainmap = opts.downsizeGainmap;
}

export function mapAvif(opts = {}) {
  const out = {};
  const hdr = opts.hdr;
  if (hdr === undefined || hdr === false || hdr === 'sdr') {
    out.target = 'avif';
  } else if (hdr === 'pq') {
    out.target = 'avif-pq';
  } else if (hdr === 'hlg') {
    out.target = 'avif-hlg';
  } else if (hdr === 'gainmap') {
    out.target = 'avif-gainmap';
  } else {
    throw new JxrcError('JXRC_ERR_INVALID_ARG', `Invalid avif hdr mode: ${hdr}`);
  }
  applyCommonQuality(out, opts);
  if (opts.depth !== undefined) out.avifDepth = opts.depth;
  if (opts.avifDepth !== undefined) out.avifDepth = opts.avifDepth;
  if (opts.speed !== undefined) out.avifSpeed = opts.speed;
  if (opts.avifSpeed !== undefined) out.avifSpeed = opts.avifSpeed;
  if (opts.chroma !== undefined) out.avifChroma = opts.chroma;
  if (opts.avifChroma !== undefined) out.avifChroma = opts.avifChroma;
  return { opts: out, requiresProcess: hdr === 'pq' || hdr === 'hlg' };
}

export function mapJxl(opts = {}) {
  const out = {};
  const hdr = opts.hdr;
  if (hdr === undefined || hdr === false || hdr === 'sdr') {
    out.target = 'jxl';
  } else if (hdr === 'linear') {
    out.target = 'jxl-linear';
  } else if (hdr === 'scrgb') {
    out.target = 'jxl-scrgb';
  } else if (hdr === 'pq') {
    out.target = 'jxl-pq';
  } else if (hdr === 'hlg') {
    out.target = 'jxl-hlg';
  } else if (hdr === 'gainmap') {
    out.target = 'jxl-gainmap';
  } else {
    throw new JxrcError('JXRC_ERR_INVALID_ARG', `Invalid jxl hdr mode: ${hdr}`);
  }
  applyCommonQuality(out, opts);
  if (opts.distance !== undefined) out.jxlDistance = opts.distance;
  if (opts.jxlDistance !== undefined) out.jxlDistance = opts.jxlDistance;
  if (opts.effort !== undefined) out.jxlEffort = opts.effort;
  if (opts.jxlEffort !== undefined) out.jxlEffort = opts.jxlEffort;
  if (opts.jpegTranscoding !== undefined) out.jpegTranscoding = opts.jpegTranscoding;
  return { opts: out, requiresProcess: hdr === 'pq' || hdr === 'hlg' || hdr === 'gainmap' };
}

export function mapJpeg(opts = {}) {
  const out = {};
  const hdr = opts.hdr;
  if (hdr === undefined || hdr === false || hdr === 'sdr') {
    out.target = 'jpeg';
  } else if (hdr === 'gainmap') {
    out.target = 'jpeg-gainmap';
  } else {
    throw new JxrcError('JXRC_ERR_INVALID_ARG', `Invalid jpeg hdr mode: ${hdr}`);
  }
  applyCommonQuality(out, opts);
  return { opts: out, requiresProcess: false };
}

export function mapPng(opts = {}) {
  const out = {};
  const hdr = opts.hdr;
  if (hdr === undefined || hdr === false || hdr === 'sdr') {
    out.target = 'png';
  } else if (hdr === 'pq' || hdr === 'hdr') {
    out.target = 'png-hdr';
  } else if (hdr === 'hlg') {
    out.target = 'png-hlg';
  } else {
    throw new JxrcError('JXRC_ERR_INVALID_ARG', `Invalid png hdr mode: ${hdr}`);
  }
  if (opts.depth !== undefined) out.pngDepth = opts.depth;
  if (opts.pngDepth !== undefined) out.pngDepth = opts.pngDepth;
  if (opts.autoBitDepth !== undefined) out.autoBitDepth = opts.autoBitDepth;
  return { opts: out, requiresProcess: hdr === 'pq' || hdr === 'hdr' || hdr === 'hlg' };
}

export function mapWebp(opts = {}) {
  const out = { target: 'webp' };
  applyCommonQuality(out, opts);
  return { opts: out, requiresProcess: false };
}
