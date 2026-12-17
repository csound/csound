"""Exercise a released 7.0.0 opcode plugin against a staged 7.x library.

Linux x86-64 and macOS use the 7.0.0 host. Windows ARM64 uses the relinked
host. Pass the Linux library directory, macOS framework parent, or Windows
bin directory. An optional --archive supplies the published ZIP offline.
"""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zipfile


BASELINES = {
    "linux": ("csound-linux-minimal-x86_64-7.0.0", "f74e897cbd1f266d85aaa0dc9d331dfb8fe4b976d8724b44aefe7eb5f4f6a43f"),
    "darwin": ("csound-macos-7.0.0", "a3fc98b7b5e4bf40de10a904977991ea20f97686e7207c0105e6e91a0f0fce67"),
    "win32": ("csound-windows-arm64-7.0.0", "0021cdcfd39ad0db81c13b6877f490751ed9cfaad3e67af0a584ae450f547f22"),
}

# stack, push and pop live in the released deprecated-opcodes plugin. Exercise
# its init routines and read back the value it passed through the plugin API.
SCORE = """<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
stack 100000
instr 1
  push 42
  iValue pop
  printf_i "released plugin returned %d\\n", 1, iValue
endin
</CsInstruments>
<CsScore>
i1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
"""


def run_test(candidate, archive, work):
    asset, digest = BASELINES[sys.platform]
    if archive is None:
        archive = work / (asset + ".zip")
        url = "https://github.com/csound/csound/releases/download/7.0.0/" + archive.name
        subprocess.run(["curl", "--fail", "--location", "--retry", "3",
                        "--output", str(archive), url], check=True)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        sys.exit("Unexpected checksum for the published " + asset + " archive")

    release_file = Path(__file__).resolve().parents[1] / "cmake" / "CsoundVersion.cmake"
    version = subprocess.check_output(["cmake", "-P", str(release_file)], encoding="utf-8").strip()
    user_home = work / "user"
    empty = work / "empty"
    empty.mkdir()
    env = dict(os.environ, CSOUND7RC="", OPCODE7DIR64=str(empty), LC_ALL="C")
    env.pop("CS_USER_PLUGINDIR", None)
    with zipfile.ZipFile(archive) as baseline:
        if sys.platform == "linux":
            library = candidate / "libcsound64.so.7.0"
            dynamic = subprocess.check_output(["readelf", "-d", library], encoding="utf-8")
            soname = [line for line in dynamic.splitlines() if "(SONAME)" in line]
            if (len(soname) != 1 or "[libcsound64.so.7.0]" not in soname[0]
                    or library.resolve() != candidate / ("libcsound64.so." + version)):
                sys.exit("The staged library must have the released SONAME and point to the full release")
            host = work / "csound"
            host.write_bytes(baseline.read(asset + "/csound"))
            host.chmod(0o755)
            plugin = "libdeprecated.so"
            payload = baseline.read(asset + "/plugins/" + plugin)
            user_plugins = user_home / ".local/lib/csound/7.0/plugins64"
            env.update(HOME=str(user_home), LD_LIBRARY_PATH=str(candidate))
        elif sys.platform == "darwin":
            framework = candidate / "CsoundLib64.framework"
            if (framework / "Versions/Current").readlink() != Path("7.0"):
                sys.exit("The staged framework must select Versions/7.0")
            package = baseline.extract("CsoundLib64-7.0.0-universal.pkg", work)
            expanded = work / "baseline"
            subprocess.run(["pkgutil", "--expand-full", package, expanded], check=True)
            old = expanded / "Payload/Applications/Csound"
            host = work / "csound"
            shutil.copy2(old / "csound", host)
            # Allow dyld to redirect the released CLI to the staging directory.
            # Its original versioned load command stays intact.
            subprocess.run(["codesign", "--force", "--sign", "-", "--options", "0", host], check=True)
            plugin = "libdeprecated.dylib"
            payload = (old / "CsoundLib64.framework/Resources/Opcodes64" / plugin).read_bytes()
            user_plugins = user_home / "Library/csound/7.0/plugins64"
            env.update(HOME=str(user_home), DYLD_FRAMEWORK_PATH=str(candidate), DYLD_PRINT_LIBRARIES="1")
        else:
            # The 7.0.0 CLI imports the retired csound64.dll. Exercise its plugin
            # with the relinked CLI, exactly as for a Windows installer upgrade.
            host = candidate / "csound.exe"
            if (candidate / "csound64.dll").exists() or not (candidate / "csound7_64.dll").is_file():
                sys.exit("The ARM64 package must contain the major-versioned DLL only")
            plugin = "deprecated.dll"
            payload = baseline.read(asset + "/build/Release/" + plugin)
            user_plugins = user_home / "csound/7.0/plugins64"
            env["LOCALAPPDATA"] = str(user_home)

    score = work / "upgrade.csd"
    score.write_text(SCORE)
    command = [host, score]
    options = dict(env=env, cwd=work, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                   encoding="utf-8", errors="replace", timeout=30)
    without = subprocess.run(command, **options)
    if without.returncode == 0:
        sys.exit("The score succeeded without the released plugin in the user directory")
    user_plugins.mkdir(parents=True)
    (user_plugins / plugin).write_bytes(payload)
    result = subprocess.run(command, **options)
    if result.returncode or "released plugin returned 42" not in result.stdout or (
        "--Csound version " + version + " " not in result.stdout
    ):
        sys.exit("Expected Csound " + version + " to execute the released plugin:\n" + result.stdout)
    if sys.platform == "darwin" and str(framework / "Versions/7.0/CsoundLib64") not in result.stdout:
        sys.exit("dyld did not load the staged framework:\n" + result.stdout)
    print("7.0.0 plugin discovered and executed by Csound " + version)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--archive", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        run_test(args.candidate.resolve(), args.archive, Path(directory).resolve())
