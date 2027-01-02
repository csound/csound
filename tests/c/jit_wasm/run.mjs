// Run the JIT tests that build.sh built, in Node.js:
//
//   node run.mjs BUILD_DIR/jit_wasm/tests.wasm [filter] [jobs]
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { spawn } from "node:child_process";
import { createJitHost } from "../../../platform/wasm-wasi/browser/src/utils/jit-host.js";

const [file, filter = "*", jobs = "4", part] = process.argv.slice(2);
if (!file) throw new Error("which tests.wasm?");

if (part === undefined) {
  const parts = Array.from({ length: Number(jobs) }, (_, i) => new Promise((done) => {
    const child = spawn(process.execPath, [fileURLToPath(import.meta.url), file, filter, jobs, String(i)]);
    let log = "";
    child.stdout.on("data", (text) => { log += text; });
    child.stderr.on("data", (text) => { log += text; });
    child.on("close", (code) => done({ code, log }));
  }));
  let failed = false;
  let passed = 0;
  for (const { code, log } of await Promise.all(parts)) {
    passed += (log.match(/^\[ {7}OK/gm) ?? []).length;
    if (code !== 0) {
      failed = true;
      console.log(log);
    } else {
      console.log((log.match(/^\[ {2}SKIPPED \].*ms\)/gm) ?? []).join("\n"));
    }
  }
  console.log(`${passed} passed${failed ? ", and some failed" : ""}`);
  process.exit(failed || passed === 0 ? 1 : 0);
}

const PAGE = 65536;
const BASE = 128 * 1024 * 1024; // more than the module's own data
const environment = [`GTEST_TOTAL_SHARDS=${jobs}`, `GTEST_SHARD_INDEX=${part}`];
const memory = new WebAssembly.Memory({ initial: BASE / PAGE, maximum: 16384 });
const view = () => new DataView(memory.buffer);
const heap = () => new Uint8Array(memory.buffer);
const text = (at, size) => Buffer.from(heap().slice(at, at + size)).toString();
let table;
let log = "";
const known = {
  ...createJitHost(memory, () => table, () => {}),
  memory,
  fd_write: (fd, list, count, written) => {
    let total = 0;
    for (let i = 0; i < count; i += 1) {
      const size = view().getUint32(list + 8 * i + 4, true);
      log += text(view().getUint32(list + 8 * i, true), size);
      total += size;
    }
    view().setUint32(written, total, true);
    return 0;
  },
  environ_sizes_get: (count, size) => {
    view().setUint32(count, environment.length, true);
    view().setUint32(size, environment.join("\0").length + 1, true);
    return 0;
  },
  environ_get: (list, at) => {
    for (const [i, value] of environment.entries()) {
      view().setUint32(list + 4 * i, at, true);
      heap().set(Buffer.from(`${value}\0`), at);
      at += value.length + 1;
    }
    return 0;
  },
  clock_time_get: (id, precision, at) => {
    view().setBigUint64(at, process.hrtime.bigint(), true);
    return 0;
  },
  random_get: (at, size) => { heap().fill(7, at, at + size); return 0; },
  proc_exit: (code) => { throw new Error(`exit ${code}`); },
  fd_prestat_get: () => 8, // no directories
  csoundWasiJsMonotonicTime: () => performance.now() / 1000,
  csoundWasiJsMessageCallback: (csound, attr, size, at) => { log += text(at, size); },
};
const module = new WebAssembly.Module(readFileSync(file));
const imports = {};
for (const { module: from, name, kind } of WebAssembly.Module.imports(module)) {
  imports[from] ??= {};
  // Whatever else it asks of the system isn't there.
  imports[from][name] = known[name] ?? (kind === "function" ? () => (from === "env" ? 0 : 52) : undefined);
}
let code = 1;
try {
  const { exports } = new WebAssembly.Instance(module, imports);
  table = exports.__indirect_function_table;
  exports._initialize();
  const argument = Buffer.from(`--gtest_filter=${filter}\0`);
  const at = exports.malloc(argument.length);
  heap().set(argument, at);
  code = exports.run_tests(at);
} catch (error) {
  log += `\n${error.stack}\n`;
}
process.stdout.write(log, () => process.exit(code));
