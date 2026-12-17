import { readFile } from "node:fs/promises";

const packages = ["@csound/wasm-bin", "@csound/browser"];
const csoundVersionKeys = ["CS_VERSION", "CS_SUBVER", "CS_PATCHLEVEL"];
const stableVersion = /^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$/;

export function readCsoundVersion(cmakeLists) {
  return csoundVersionKeys.map((key) => {
    const assignment = new RegExp(
      String.raw`^[ \t]*set[ \t]*\([ \t]*${key}[ \t]+"(0|[1-9]\d*)"[ \t]*\)[ \t]*(?:#[^\r\n]*)?\r?$`,
      "gm",
    );
    const matches = [...cmakeLists.matchAll(assignment)];
    const value = Number(matches[0]?.[1]);
    if (matches.length !== 1 || !Number.isSafeInteger(value)) {
      throw new Error(`Expected one numeric ${key} assignment in CMakeLists.txt`);
    }
    return value;
  });
}

export function nextNpmVersion([major, minor, csoundPatch], publishedVersions) {
  let patch = csoundPatch;
  for (const version of publishedVersions) {
    const match = stableVersion.exec(version);
    if (!match) continue;

    const [publishedMajor, publishedMinor, publishedPatch] = match.slice(1).map(Number);
    if (publishedMajor > major || (publishedMajor === major && publishedMinor > minor)) {
      throw new Error(`Refusing to publish Csound ${major}.${minor} to latest after ${version}`);
    }
    if (publishedMajor === major && publishedMinor === minor) {
      patch = Math.max(patch, publishedPatch + 1);
    }
  }
  if (!Number.isSafeInteger(patch)) {
    throw new Error(`No valid npm patch number remains for Csound ${major}.${minor}`);
  }
  return `${major}.${minor}.${patch}`;
}

async function fetchPublishedVersions(packageName) {
  // Use npm's write-oriented read to bypass cached versions between releases.
  const url = `https://registry.npmjs.org/${encodeURIComponent(packageName)}?write=true`;
  const response = await fetch(url, {
    headers: { Accept: "application/json", "Cache-Control": "no-cache" },
    redirect: "error",
    signal: AbortSignal.timeout(30_000),
  });
  if (!response.ok) {
    throw new Error(`Could not read ${packageName} from the npm registry (HTTP ${response.status})`);
  }

  const metadata = await response.json();
  const versions = metadata?.versions;
  if (
    metadata?.name !== packageName ||
    !versions ||
    typeof versions !== "object" ||
    Array.isArray(versions) ||
    Object.keys(versions).length === 0
  ) {
    throw new Error(`The npm registry returned invalid version metadata for ${packageName}`);
  }
  return [...Object.keys(versions), ...Object.keys(metadata.time ?? {})];
}

if (import.meta.main) {
  try {
    const [cmakePath, packageName] = process.argv.slice(2);
    if (process.argv.length !== 4 || !packages.includes(packageName)) {
      throw new Error("Usage: npm-release-version.mjs CMakeLists.txt @csound/{wasm-bin,browser}");
    }
    const csoundVersion = readCsoundVersion(await readFile(cmakePath, "utf8"));
    const publishedVersions = await fetchPublishedVersions(packageName);
    console.log(nextNpmVersion(csoundVersion, publishedVersions));
  } catch (error) {
    console.error(error.message);
    process.exitCode = 1;
  }
}
