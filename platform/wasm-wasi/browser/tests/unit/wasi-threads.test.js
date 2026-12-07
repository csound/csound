import assert from "node:assert/strict";
import { Worker, MessageChannel } from "node:worker_threads";
import {
  createWasiThreadHost,
  superviseWasiPerformance,
  WASI_THREAD_IDLE,
  WASI_THREAD_RESERVED,
  WASI_THREAD_RUNNING,
  WASI_THREAD_STOPPED,
  WASI_THREAD_STRIDE,
} from "../../src/utils/wasi-threads.js";
import {
  createWasiClockImports,
  createWasiThreadEnvironment,
  createWasiThreadImports,
} from "../../src/utils/wasi-threads-imports.js";

const memory = () => new WebAssembly.Memory({ initial: 1, maximum: 2, shared: true });
function withClockGlobals(overrides, run) {
  const previous = Object.keys(overrides).map((name) => [
    name,
    Object.getOwnPropertyDescriptor(globalThis, name),
  ]);
  try {
    for (const [name, value] of Object.entries(overrides)) {
      Object.defineProperty(globalThis, name, { value, configurable: true });
    }
    return run();
  } finally {
    for (const [name, descriptor] of previous) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor);
      else delete globalThis[name];
    }
  }
}
const string = (value) => [value.length, ...new TextEncoder().encode(value)];
const section = (id, bytes) => [id, bytes.length, ...bytes];
// A real worker instance stores its assigned tid at the shared argument pointer.
// Passing -1 traps, allowing the UI-side failure path to run while the host waits.
const threadModule = () =>
  new WebAssembly.Module(
    new Uint8Array([
      0,
      97,
      115,
      109,
      1,
      0,
      0,
      0,
      ...section(1, [1, 0x60, 2, 0x7f, 0x7f, 0]),
      ...section(2, [1, ...string("env"), ...string("memory"), 2, 3, 1, 2]),
      ...section(3, [1, 0]),
      ...section(7, [1, ...string("wasi_thread_start"), 0, 0]),
      ...section(
        10,
        [
          1, 19, 0, 0x20, 1, 0x41, 0x7f, 0x46, 0x04, 0x40, 0x00, 0x0b, 0x20, 1, 0x20, 0, 0xfe, 0x17,
          2, 0, 0x0b,
        ],
      ),
    ]),
  );
const tick = () => new Promise((resolve) => setTimeout(resolve, 5));
async function until(predicate) {
  const deadline = Date.now() + 3000;
  while (!predicate()) {
    if (Date.now() > deadline) throw new Error("Worker did not make progress");
    await tick();
  }
}

class FakeWorker extends EventTarget {
  postMessage(data) {
    this.data = data;
  }
  terminate() {
    this.terminated = true;
  }
  ready() {
    const control = new Int32Array(this.data.control);
    Atomics.store(control, 1 + this.data.index * WASI_THREAD_STRIDE, WASI_THREAD_IDLE);
    this.dispatchEvent(new MessageEvent("message", { data: { type: "ready" } }));
  }
}

describe("WASI thread host", () => {
  it("starts workers when the parent has no performance time origin", async () => {
    const worker = new FakeWorker();
    const host = withClockGlobals({ performance: undefined }, () =>
      createWasiThreadHost({
        module: threadModule(),
        memory: memory(),
        poolSize: 1,
        createWorker: () => worker,
      }),
    );
    try {
      worker.ready();
      await host.ready;
      assert.equal(worker.data.clockOrigin, undefined);
    } finally {
      host.dispose();
    }
  });

  it("does not admit threads before every worker is ready or above pool capacity", async () => {
    const workers = [];
    const shared = memory();
    const host = createWasiThreadHost({
      module: threadModule(),
      memory: shared,
      poolSize: 2,
      createWorker: () => {
        const worker = new FakeWorker();
        workers.push(worker);
        return worker;
      },
    });
    try {
      assert.equal(host.threadSpawn(128), -6);
      workers[0].ready();
      assert.equal(host.threadSpawn(128), -6);
      workers[1].ready();
      await host.ready;
      assert.equal(host.threadSpawn(128), 2);
      host.threadSpawn(132, 64);
      assert.equal(new DataView(shared.buffer).getUint32(64, true), 0);
      assert.equal(new DataView(shared.buffer).getUint32(68, true), 3);
      assert.equal(host.threadSpawn(136), -6);
      Atomics.store(host.control, 1, WASI_THREAD_IDLE);
      assert.equal(host.threadSpawn(136), 4);
    } finally {
      host.dispose();
    }
    assert.equal(host.threadSpawn(140), -6);
    assert.ok(workers.every((worker) => worker.terminated));
  });

  for (const stopSlot of [false, true]) {
    it(`releases a failed reservation without consuming an ID (slot stopped: ${stopSlot})`, async () => {
      const worker = new FakeWorker();
      const host = createWasiThreadHost({
        module: threadModule(),
        memory: memory(),
        poolSize: 1,
        createWorker: () => worker,
      });
      worker.ready();
      await host.ready;
      const compareExchange = Atomics.compareExchange;
      try {
        Atomics.compareExchange = (array, index, expected, replacement) => {
          if (
            array === host.control &&
            expected === WASI_THREAD_RESERVED &&
            replacement === WASI_THREAD_RUNNING &&
            stopSlot
          )
            Atomics.store(array, index, WASI_THREAD_STOPPED);
          const result = compareExchange(array, index, expected, replacement);
          if (array === host.control && replacement === WASI_THREAD_RESERVED && !stopSlot)
            Atomics.store(array, 0, 1);
          return result;
        };
        assert.equal(host.threadSpawn(128), -6);
        assert.equal(
          Atomics.load(host.control, 1),
          stopSlot ? WASI_THREAD_STOPPED : WASI_THREAD_IDLE,
        );
      } finally {
        Atomics.compareExchange = compareExchange;
      }
      try {
        Atomics.store(host.control, 0, 0);
        Atomics.store(host.control, 1, WASI_THREAD_IDLE);
        assert.equal(host.threadSpawn(128), 2);
      } finally {
        host.dispose();
      }
    });
  }

  it("rejects readiness and releases the whole pool on a startup error", async () => {
    const workers = [];
    let failure;
    const host = createWasiThreadHost({
      module: threadModule(),
      memory: memory(),
      poolSize: 2,
      onError: (error) => {
        failure = error;
      },
      createWorker: () => {
        const worker = new FakeWorker();
        workers.push(worker);
        return worker;
      },
    });
    workers[0].dispatchEvent(
      new MessageEvent("message", { data: { type: "fatal", message: "bad import" } }),
    );
    await assert.rejects(host.ready, /bad import/);
    assert.match(failure.message, /bad import/);
    assert.ok(workers.every((worker) => worker.terminated));
    assert.equal(Atomics.load(host.control, 0), 2);
  });

  it("bounds startup when a worker never replies", async () => {
    const worker = new FakeWorker();
    const host = createWasiThreadHost({
      module: threadModule(),
      memory: memory(),
      poolSize: 1,
      readyTimeout: 10,
      createWorker: () => worker,
    });
    await assert.rejects(host.ready, /did not become ready/);
    assert.equal(worker.terminated, true);
    assert.equal(host.threadSpawn(128), -6);
  });

  it("runs real child instances and reports a trap directly to their UI owner", async () => {
    const workers = [];
    const ports = [];
    let fatal;
    const shared = memory();
    const host = createWasiThreadHost({
      module: threadModule(),
      memory: shared,
      poolSize: 2,
      createWorker: () => {
        const worker = new Worker(new URL("./fixtures/wasi-thread-worker.mjs", import.meta.url));
        workers.push(worker);
        worker.on("message", (data) => {
          if (data.type === "wasi-thread-fatal") fatal = data.message;
        });
        const { port1, port2 } = new MessageChannel();
        ports.push(port2);
        worker.postMessage({ type: "connect", port: port1 }, [port1]);
        return {
          addEventListener: (...args) => port2.addEventListener(...args),
          postMessage: (...args) => port2.postMessage(...args),
          start: () => port2.start(),
          terminate: () => {},
        };
      },
    });
    try {
      await host.ready;
      const words = new Int32Array(shared.buffer);
      const first = host.threadSpawn(128);
      await until(() => Atomics.load(words, 32) === first);
      const second = host.threadSpawn(132);
      await until(() => Atomics.load(words, 33) === second);
      assert.notEqual(first, second);
      await until(() => Atomics.load(host.control, 1) === WASI_THREAD_IDLE);
      host.threadSpawn(-1);
      await until(() => fatal !== undefined);
      assert.match(fatal, /unreachable/);
      assert.equal(Atomics.load(host.control, 0), 2);
      assert.equal(host.threadSpawn(136), -6);
    } finally {
      host.dispose();
      for (const port of ports) port.close();
      await Promise.all(workers.map((worker) => worker.terminate()));
    }
  });
});

describe("WASI thread imports", () => {
  it("rejects blocking sleeps on local hosts even with a control buffer", () => {
    const shared = memory();
    const control = new Int32Array(new SharedArrayBuffer(16));
    const clocks = createWasiClockImports({ memory: shared, control, mayBlock: false });
    const view = new DataView(shared.buffer);
    view.setBigUint64(88, 1000000n, true);
    assert.throws(() => clocks.poll_oneoff(64, 128, 1, 32), /requires a worker thread host/);
    view.setBigUint64(88, 0n, true);
    assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 0);
    assert.equal(clocks.poll_oneoff(64, 128, 0, 32), 28);
  });

  it("uses the supplied audio clock for reads and absolute polls", () => {
    const shared = memory();
    const view = new DataView(shared.buffer);
    for (const performance of [undefined, { now: () => 10 }, { now: () => 10, timeOrigin: 1000 }]) {
      withClockGlobals({ performance, currentTime: 1.5, Date: { now: () => 1_700_000_000_000 } }, () => {
        const clocks = createWasiClockImports({
          memory: shared,
          monotonicNow: () => globalThis.currentTime * 1000,
        });
        const environment = createWasiThreadEnvironment({ memory: shared, postMessage: () => {} });
        assert.equal(environment.csoundWasiJsMonotonicTime(), performance ? 10 : 0);
        assert.equal(clocks.clock_time_get(1, 0n, 16), 0);
        assert.equal(view.getBigUint64(16, true), 1_500_000_000n);

        view.setUint32(80, 1, true);
        view.setBigUint64(88, 1_499_000_000n, true);
        view.setUint16(104, 1, true);
        assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 0);
        assert.equal(view.getUint32(32, true), 1);
      });
    }
  });

  it("keeps the host clock nondecreasing when Date.now moves backward", () => {
    let wallTime = 1_700_000_000_000;
    withClockGlobals({ performance: undefined, Date: { now: () => wallTime } }, () => {
      const { csoundWasiJsMonotonicTime: read } = createWasiThreadEnvironment({
        memory: memory(),
        postMessage: () => {},
      });
      assert.equal(read(), 0);
      wallTime += 15;
      assert.equal(read(), 15);
      wallTime -= 10;
      assert.equal(read(), 15);
      wallTime += 15;
      assert.equal(read(), 20);
    });
  });

  it("uses local performance.now when no time origin is available", () => {
    const shared = memory();
    const view = new DataView(shared.buffer);
    let milliseconds = 12.5;
    const performance = {
      now() {
        assert.equal(this, performance);
        return milliseconds;
      },
    };
    withClockGlobals({ performance, currentTime: 1.5 }, () => {
      for (const clockOrigin of [undefined, 1000]) {
        milliseconds = 12.5;
        const clocks = createWasiClockImports({ memory: shared, clockOrigin });
        assert.equal(clocks.clock_time_get(1, 0n, 16), 0);
        const deadline = view.getBigUint64(16, true);
        assert.equal(deadline, 12_500_000n);

        milliseconds = 13;
        assert.equal(clocks.clock_time_get(1, 0n, 16), 0);
        assert.equal(view.getBigUint64(16, true), 13_000_000n);
        view.setUint32(80, 1, true);
        view.setBigUint64(88, deadline, true);
        view.setUint16(104, 1, true);
        assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 0);
        assert.equal(view.getUint32(32, true), 1);
      }
    });
  });

  it("uses a finite local time origin to rebase worker clock readings", () => {
    const shared = memory();
    const view = new DataView(shared.buffer);
    const timeOrigin = 1_700_000_000_250;
    const performance = { timeOrigin, now: () => 12.5 };
    withClockGlobals({ performance }, () => {
      for (const [clockOrigin, expected] of [
        [undefined, 12_500_000n],
        [timeOrigin - 250, 262_500_000n],
      ]) {
        const clocks = createWasiClockImports({ memory: shared, clockOrigin });
        assert.equal(clocks.clock_time_get(1, 0n, 16), 0);
        assert.equal(view.getBigUint64(16, true), expected);
      }
    });
  });

  it("provides a parent-aligned f64 host clock to Wasm workers", () => {
    const module = new WebAssembly.Module(
      new Uint8Array([
        0, 97, 115, 109, 1, 0, 0, 0,
        ...section(1, [1, 0x60, 0, 1, 0x7c]),
        ...section(2, [1, ...string("env"), ...string("csoundWasiJsMonotonicTime"), 0, 0]),
        ...section(7, [1, ...string("read"), 0, 0]),
      ]),
    );
    const timeOrigin = 1_700_000_000_250;
    const performance = { timeOrigin, now: () => 12.5 };
    withClockGlobals({ performance }, () => {
      const imports = createWasiThreadImports({
        module,
        memory: memory(),
        control: new Int32Array(new SharedArrayBuffer(16)),
        index: 0,
        clockOrigin: timeOrigin - 250,
        postMessage: () => {},
      });
      const instance = new WebAssembly.Instance(module, imports);
      assert.equal(instance.exports.read(), 262.5);
    });
  });

  it("implements nanosleep clock events and rejects filesystem polling", () => {
    const shared = memory();
    const control = new Int32Array(new SharedArrayBuffer(16));
    const clocks = createWasiClockImports({ memory: shared, control, mayBlock: true });
    const view = new DataView(shared.buffer);
    view.setBigUint64(64, 123n, true);
    view.setBigUint64(88, 1000000n, true);
    assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 0);
    assert.equal(view.getBigUint64(128, true), 123n);
    assert.equal(view.getUint16(136, true), 0);
    assert.equal(view.getUint32(32, true), 1);
    view.setUint8(72, 1);
    assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 58);
    view.setUint8(72, 0);
    Atomics.store(control, 0, 1);
    assert.throws(() => clocks.poll_oneoff(64, 128, 1, 32), /stopped/);
  });

  it("uses the parent clock origin and returns elapsed absolute timers immediately", () => {
    const shared = memory();
    const control = new Int32Array(new SharedArrayBuffer(16));
    const clocks = createWasiClockImports({
      memory: shared,
      control,
      clockOrigin: performance.timeOrigin - 1000,
      mayBlock: true,
    });
    assert.equal(clocks.clock_time_get(1, 0n, 32), 0);
    const view = new DataView(shared.buffer);
    assert.ok(view.getBigUint64(32, true) >= 1000000000n);
    view.setUint32(80, 1, true);
    view.setUint16(104, 1, true);
    assert.equal(clocks.poll_oneoff(64, 128, 1, 32), 0);
    assert.equal(view.getUint32(32, true), 1);
  });

  it("denies nested spawn and file syscalls without creating descriptor copies", () => {
    const module = new WebAssembly.Module(
      new Uint8Array([
        0,
        97,
        115,
        109,
        1,
        0,
        0,
        0,
        ...section(1, [1, 0x60, 0, 1, 0x7f]),
        ...section(2, [1, ...string("wasi_snapshot_preview1"), ...string("fd_read"), 0, 0]),
      ]),
    );
    const shared = memory();
    const imports = createWasiThreadImports({
      module,
      memory: shared,
      control: new Int32Array(new SharedArrayBuffer(16)),
      index: 0,
      postMessage: () => {},
    });
    assert.equal(imports.wasi_snapshot_preview1.fd_read(), 52);
    assert.equal(imports.wasi["thread-spawn"](128), -6);
    imports.wasi["thread-spawn"](128, 64);
    assert.equal(new DataView(shared.buffer).getUint32(64, true), 1);
    assert.equal(new DataView(shared.buffer).getUint32(68, true), 6);
  });
});

describe("WASI performance supervision", () => {
  it("forwards a deferred render trap to the UI supervisor", async () => {
    const trap = new WebAssembly.RuntimeError("render trap");
    const failures = [];
    const render = superviseWasiPerformance(
      async () => {
        await Promise.resolve();
        throw trap;
      },
      (error) => failures.push(error),
    );
    await render({});
    assert.deepEqual(failures, [trap]);
  });

  it("leaves a completed render alone", async () => {
    let rendered;
    const render = superviseWasiPerformance(
      async (payload) => {
        rendered = payload;
      },
      () => assert.fail("no fatal error"),
    );
    await render(42);
    assert.equal(rendered, 42);
  });
});
