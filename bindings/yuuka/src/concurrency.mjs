import os from 'node:os';
import { JxrcError } from './errors.mjs';

function cpuCount() {
  const cpus = os.cpus();
  return Array.isArray(cpus) && cpus.length > 0 ? cpus.length : 4;
}

class ConcurrencyController {
  #limit;
  #active = 0;
  #queue = [];

  constructor(initialLimit) {
    this.#limit = initialLimit;
  }

  get limit() {
    return this.#limit;
  }

  setLimit(n) {
    if (!Number.isInteger(n) || n < 1) {
      throw new JxrcError('JXRC_ERR_INVALID_ARG', 'concurrency must be a positive integer');
    }
    this.#limit = n;
    this.#drain();
    return this.#limit;
  }

  async run(fn) {
    if (this.#active >= this.#limit) {
      await new Promise((resolve) => this.#queue.push(resolve));
    }
    this.#active++;
    try {
      return await fn();
    } finally {
      this.#active--;
      this.#drain();
    }
  }

  #drain() {
    while (this.#active < this.#limit && this.#queue.length > 0) {
      const next = this.#queue.shift();
      next();
    }
  }
}

const initialConcurrency = Math.max(1, Math.min(4, Math.floor(cpuCount() / 2) || 1));
const controller = new ConcurrencyController(initialConcurrency);

export function concurrency(n) {
  if (n === undefined) return controller.limit;
  return controller.setLimit(n);
}

export function runWithConcurrency(fn) {
  return controller.run(fn);
}

export function defaultThreadsForJob() {
  return Math.max(1, Math.min(8, Math.floor(cpuCount() / controller.limit) || 1));
}
