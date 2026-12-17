import assert from "node:assert/strict";
import { test } from "node:test";

import { nextNpmVersion, readCsoundVersion } from "./npm-release-version.mjs";

const cmakeLists = `
set(CS_VERSION "7")
set(CS_SUBVER "10")
set(CS_PATCHLEVEL "3")
`;

test("reads the three CMake version assignments", () => {
  assert.deepEqual(readCsoundVersion(cmakeLists), [7, 10, 3]);
});

test("rejects a missing, invalid, or repeated version assignment", () => {
  assert.throws(() => readCsoundVersion('set(CS_VERSION "7")'), /CS_SUBVER/);
  assert.throws(() => readCsoundVersion(cmakeLists.replace('"3"', '"03"')), /CS_PATCHLEVEL/);
  assert.throws(() => readCsoundVersion(cmakeLists + cmakeLists), /CS_VERSION/);
});

test("uses the CMake patch for a new release line or a higher patch floor", () => {
  assert.equal(nextNpmVersion([7, 10, 3], ["7.9.9", "7.10.8-beta.1"]), "7.10.3");
  assert.equal(nextNpmVersion([7, 10, 3], ["7.10.1", "7.10.2"]), "7.10.3");
});

test("increments the highest stable npm patch for each package independently", () => {
  const coreVersion = [7, 0, 0];
  assert.equal(nextNpmVersion(coreVersion, ["7.0.0-beta31", "7.0.0"]), "7.0.1");
  assert.equal(nextNpmVersion(coreVersion, ["7.0.12", "7.0.9", "7.0.0"]), "7.0.13");
});

test("refuses to publish an older series to latest", () => {
  assert.throws(() => nextNpmVersion([7, 9, 0], ["7.10.0"]), /after 7\.10\.0/);
  assert.throws(() => nextNpmVersion([7, 9, 0], ["8.0.0"]), /after 8\.0\.0/);
});
