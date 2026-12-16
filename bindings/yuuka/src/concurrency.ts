import os from "node:os";
import { JxrcError } from "./errors.js";

function cpuCount(): number {
  const cpus = os.cpus();
  return Array.isArray(cpus) && cpus.length > 0 ? cpus.length : 4;
}

class ConcurrencyController {
  #limit: number;
  #active = 0;
  #queue: Array<() => void> = [];

  constructor(initialLimit: number) {
    this.#limit = initialLimit;
  }

  get limit(): number {
    return this.#limit;
  }

  setLimit(n: number): number {
    if (!Number.isInteger(n) || n < 1) {
      throw new JxrcError(
        "JXRC_ERR_INVALID_ARG",
        "concurrency must be a positive integer",
      );
    }
    this.#limit = n;
    this.#drain();
    return this.#limit;
  }

  async run<T>(fn: () => Promise<T>): Promise<T> {
    if (this.#active >= this.#limit) {
      await new Promise<void>((resolve) => this.#queue.push(resolve));
    }
    this.#active++;
    try {
      return await fn();
    } finally {
      this.#active--;
      this.#drain();
    }
  }

  #drain(): void {
    while (this.#active < this.#limit && this.#queue.length > 0) {
      const next = this.#queue.shift();
      next?.();
    }
  }
}

const initialConcurrency = Math.max(
  1,
  Math.min(4, Math.floor(cpuCount() / 2) || 1),
);
const controller = new ConcurrencyController(initialConcurrency);

export function concurrency(n?: number): number {
  if (n === undefined) return controller.limit;
  return controller.setLimit(n);
}

export function runWithConcurrency<T>(fn: () => Promise<T>): Promise<T> {
  return controller.run(fn);
}

export function defaultThreadsForJob(): number {
  return Math.max(
    1,
    Math.min(8, Math.floor(cpuCount() / controller.limit) || 1),
  );
}
