/*
 * Copyright (c) The Csound Developers
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/**
 * Copies Csound's functions into the table of a plugin that has one of its own, but
 * not compiled code. Only Csound calls that, and a copy would keep it from being
 * collected after Csound has freed it.
 * @param {!WebAssembly.Table} from
 * @param {!WebAssembly.Table} to
 * @param {!Set<number>} places the ones of compiled code
 */
export function copyFunctionsForPlugin(from, to, places) {
  for (let index = 0; index < from.length; index += 1) {
    const fn = from.get(index);
    if (fn && !places.has(index)) {
      to.set(index, fn);
    }
  }
}

/**
 * The imports with which Csound's JIT compiler turns modules that it has written
 * into functions. See Engine/jit/jit_wasm.c.
 * @param {!WebAssembly.Memory} memory
 * @param {function(): !WebAssembly.Table} getTable Csound's function table
 * @param {function(): void} grown called when the table has grown
 * @param {!Set<number>=} places where compiled code is in the table, kept up to date
 */
export function createJitHost(memory, getTable, grown, places = new Set()) {
  // Places in the table that were given back, by how many there are together
  const free = new Map();

  const release = (first, count) => {
    const table = getTable();
    for (let index = first; index < first + count; index += 1) {
      table.set(index, null);
      places.delete(index);
    }
    if (!free.has(count)) free.set(count, []);
    free.get(count).push(first);
  };

  return {
    "csoundWasiJsJitLoad": (bytes, size, count) => {
      let first;
      try {
        // Compiling now, since Csound waits. This fails where the page's content
        // security policy forbids it, and then Csound interprets. The addresses
        // are signed here, so those above 2 GiB arrive as negative numbers. This
        // takes a copy, as browsers don't compile from memory that is shared.
        const code = new WebAssembly.Module(
          new Uint8Array(memory.buffer, bytes >>> 0, size >>> 0).slice(),
        );
        const table = getTable();
        const unused = free.get(count);
        first = unused && unused.pop();
        if (first === undefined) {
          first = table.grow(count);
          grown();
        }
        // Its functions are then in the table, and nothing else is needed of it.
        // eslint-disable-next-line no-new
        new WebAssembly.Instance(code, {
          "env": { "memory": memory, "table": table, "first": first },
        });
        for (let index = first; index < first + count; index += 1) {
          places.add(index);
        }
        return first;
      } catch (error) {
        console.warn("Csound's JIT compiler could not load its code:", error);
        if (first !== undefined) release(first, count);
        return 0;
      }
    },
    "csoundWasiJsJitFree": release,
  };
}
