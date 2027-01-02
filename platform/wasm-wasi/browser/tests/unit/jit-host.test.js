import assert from "node:assert/strict";
import { copyFunctionsForPlugin, createJitHost } from "../../src/utils/jit-host.js";

// Two functions that return 10 and 20, laid out as Engine/jit/jit_wasm.c does it.
const code = new Uint8Array([
  0, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
  1, 5, 1, 0x60, 0, 1, 0x7f,
  2, 42, 3,
  3, 0x65, 0x6e, 0x76, 6, 0x6d, 0x65, 0x6d, 0x6f, 0x72, 0x79, 2, 0, 1,
  3, 0x65, 0x6e, 0x76, 5, 0x74, 0x61, 0x62, 0x6c, 0x65, 1, 0x70, 0, 1,
  3, 0x65, 0x6e, 0x76, 5, 0x66, 0x69, 0x72, 0x73, 0x74, 3, 0x7f, 0,
  3, 3, 2, 0, 0,
  9, 8, 1, 0, 0x23, 0, 0x0b, 2, 0, 1,
  10, 11, 2, 4, 0, 0x41, 10, 0x0b, 4, 0, 0x41, 20, 0x0b,
]);

describe("JIT host", () => {
  const prepare = () => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    const table = new WebAssembly.Table({ initial: 5, element: "anyfunc" });
    let grown = 0;
    const places = new Set();
    const host = createJitHost(memory, () => table, () => { grown += 1; }, places);
    new Uint8Array(memory.buffer).set(code, 64);
    return {
      table,
      places,
      load: (size = code.length, count = 2) => host.csoundWasiJsJitLoad(64, size, count),
      free: host.csoundWasiJsJitFree,
      grown: () => grown,
    };
  };

  it("puts the functions side by side in the table", () => {
    const { table, load, grown } = prepare();
    assert.equal(load(), 5);
    assert.equal(table.get(5)(), 10);
    assert.equal(table.get(6)(), 20);
    assert.equal(load(), 7);
    assert.equal(table.get(8)(), 20);
    assert.equal(grown(), 2);
  });

  it("empties the places of freed code and uses them again", () => {
    const { table, load, free, grown } = prepare();
    const first = load();
    const second = load();
    free(first, 2);
    assert.equal(table.get(first), null);
    assert.equal(table.get(first + 1), null);
    assert.equal(table.get(second)(), 10);
    assert.equal(load(), first);
    assert.equal(table.get(first)(), 10);
    assert.equal(grown(), 2);
    assert.equal(table.length, 9);
  });

  it("returns 0 for code that cannot be loaded, and leaves the table alone", () => {
    const { table, load, grown } = prepare();
    const { warn } = console;
    console.warn = () => {};
    try {
      assert.equal(load(code.length - 3), 0);
      assert.equal(load(code.length - 3), 0);
    } finally {
      console.warn = warn;
    }
    assert.equal(table.length, 5);
    assert.equal(grown(), 0);
    assert.equal(load(), 5);
  });

  it("keeps compiled code out of the tables of plugins", () => {
    const { table, places, load, free } = prepare();
    const first = load();
    const second = load();
    table.set(1, table.get(first)); // stands for one of Csound's own functions
    free(first, 2);
    table.set(first, table.get(1)); // and so does this, in a place that is free again
    const copy = new WebAssembly.Table({ initial: table.length, element: "anyfunc" });
    copyFunctionsForPlugin(table, copy, places);
    assert.equal(copy.get(1)(), 10);
    assert.equal(copy.get(first)(), 10);
    assert.equal(copy.get(second), null);
    assert.equal(copy.get(second + 1), null);
  });
});
