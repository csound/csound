"""Install the macOS package as a downloaded file, load a third-party plugin and
use the JIT.

The package is quarantined like a browser download, installed with the system
installer, and then exercised with an ad-hoc signed plugin compiled from the
fixture source. Both --opcode-lib and the user plugin directory are tested.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time


OPCODE = "requested_opcode_fixture"
SCORE = """<CsoundSynthesizer>
<CsOptions>
-n -d -m0
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
instr 1
  iValue requested_opcode_fixture 42
  printf_i "third-party plugin returned %d\\n", 1, iValue
endin
</CsInstruments>
<CsScore>
i1 0 0.01
e
</CsScore>
</CsoundSynthesizer>
"""

JIT_SCORE = """<CsoundSynthesizer>
<CsOptions>
-n -d --enable-jit -v512
</CsOptions>
<CsInstruments>
sr = 48000
ksmps = 32
nchnls = 1
0dbfs = 1
opcode filt,a,ak
  setksmps 1
  ain, kc xin
  ky init 0
  ky = ky + kc * (ain[0] - ky)
  xout a(ky)
endop
instr 1
  a1 oscili 0.3, 440
  a2 filt a1, 0.2
  out a2
endin
</CsInstruments>
<CsScore>
i1 0 0.1
e
</CsScore>
</CsoundSynthesizer>
"""


def run(command, **kwargs):
    result = subprocess.run(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        encoding="utf-8", errors="replace", **kwargs
    )
    if result.returncode:
        sys.exit(
            "Command failed ({}): {}\n{}".format(
                result.returncode, " ".join(str(part) for part in command),
                result.stdout
            )
        )
    return result


def package_is_signed(package):
    result = subprocess.run(
        ["pkgutil", "--check-signature", str(package)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        encoding="utf-8", errors="replace"
    )
    return (result.returncode == 0 and
            "signed by a developer certificate" in result.stdout)


def package_is_notarized(package):
    if not package_is_signed(package):
        return False
    result = subprocess.run(
        ["xcrun", "stapler", "validate", str(package)],
        stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        encoding="utf-8", errors="replace"
    )
    return result.returncode == 0


def check_listing(command, env, work):
    result = run(command, env=env, cwd=work, timeout=60)
    if OPCODE not in result.stdout:
        sys.exit(
            "Expected {} in opcode listing:\n{}".format(OPCODE, result.stdout)
        )


def check_example(command, env, work):
    result = run(command, env=env, cwd=work, timeout=60)
    if "third-party plugin returned 42" not in result.stdout:
        sys.exit(
            "Expected third-party plugin output:\n{}".format(result.stdout)
        )
    if "failed to load" in result.stdout.lower():
        sys.exit("Plugin failed to load:\n{}".format(result.stdout))


def check_jit(csound, env, work):
    """The arm64 half compiles. The Intel half has no JIT and interprets."""
    score = work / "jit.csd"
    score.write_text(JIT_SCORE)
    for arch, expected in (("arm64", "JIT filt compiled for"),
                           ("x86_64", "unknown long option: '--enable-jit'")):
        command = ["arch", "-" + arch]
        if subprocess.run(command + ["/usr/bin/true"],
                          stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL).returncode:
            print("Skipped {}, which this Mac cannot run".format(arch))
            continue
        result = run(command + [str(csound), str(score)], env=env, cwd=work,
                     timeout=60)
        # It says "compiled" before it asks for executable memory.
        if (expected not in result.stdout or
                "JIT filt interpreted" in result.stdout):
            sys.exit("Expected {} from {}:\n{}".format(
                expected, arch, result.stdout))
        print("JIT checked on {}".format(arch))


def run_test(package, plugin_source, include_dirs, work):
    install_prefix = Path("/Applications/Csound")
    csound = install_prefix / "csound"

    plugin = work / "libthirdparty_plugin.dylib"
    compile_command = ["clang", "-dynamiclib", "-DBUILD_PLUGINS",
                       str(plugin_source)]
    for include_dir in include_dirs:
        compile_command.extend(["-I", str(include_dir)])
    compile_command.extend(["-o", str(plugin)])
    run(compile_command)
    run(["codesign", "--force", "--sign", "-", "--timestamp=none",
         str(plugin)])

    signed = package_is_signed(package)
    notarized = package_is_notarized(package)
    print("Package signed: {}; notarized: {}".format(signed, notarized))

    quarantine = "0081;{:x};Safari;".format(int(time.time()))
    run(["xattr", "-w", "com.apple.quarantine", quarantine, str(package)])
    stored = run(["xattr", "-p", "com.apple.quarantine", str(package)])
    if stored.stdout.strip() != quarantine:
        sys.exit("Quarantine attribute was not applied to the package")

    if not notarized:
        # Fork PRs have no signing secrets, so Gatekeeper would reject a
        # quarantined package. Remove the simulated download marker and allow
        # the unsigned package so the plugin-loading test can still run.
        run(["xattr", "-d", "com.apple.quarantine", str(package)])

    install_command = ["sudo", "installer"]
    if not notarized:
        install_command.append("-allowUntrusted")
    install_command.extend(["-pkg", str(package), "-target", "/"])
    installed = False
    try:
        installed = True
        run(install_command, timeout=300)

        if not csound.is_file():
            sys.exit("Installed Csound executable was not found at " +
                     str(csound))

        home = work / "home"
        empty = work / "empty"
        home.mkdir()
        empty.mkdir()
        env = dict(os.environ, HOME=str(home), CSOUND7RC="",
                   OPCODE7DIR64=str(empty), LC_ALL="C")
        env.pop("CS_USER_PLUGINDIR", None)

        score = work / "example.csd"
        score.write_text(SCORE)

        # Explicit --opcode-lib, as used by the CLI and the LSP.
        check_listing([str(csound), "-z1", "--opcode-lib=" + str(plugin)],
                      env, work)
        check_example(
            [str(csound), "--opcode-lib=" + str(plugin), str(score)],
            env, work
        )

        # Install into the default user plugin directory and load implicitly.
        user_plugins = home / "Library/csound/7.0/plugins64"
        user_plugins.mkdir(parents=True)
        shutil.copy2(plugin, user_plugins / plugin.name)
        check_listing([str(csound), "-z1"], env, work)
        check_example([str(csound), str(score)], env, work)

        print("Third-party plugin loaded by installed package")

        check_jit(csound, env, work)
    finally:
        if installed and install_prefix.exists():
            subprocess.run(["sudo", "rm", "-rf", str(install_prefix)],
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--plugin-source", type=Path, required=True)
    parser.add_argument("--include-dir", type=Path, action="append",
                        required=True)
    args = parser.parse_args()

    package = args.package.resolve()
    plugin_source = args.plugin_source.resolve()
    include_dirs = [path.resolve() for path in args.include_dir]
    for path in [package, plugin_source] + include_dirs:
        if not path.exists():
            sys.exit("Missing path: " + str(path))

    install_prefix = Path("/Applications/Csound")
    if install_prefix.exists():
        sys.exit(
            "{} already exists; remove it before running this test".format(
                install_prefix
            )
        )

    with tempfile.TemporaryDirectory() as directory:
        run_test(package, plugin_source, include_dirs, Path(directory))


if __name__ == "__main__":
    main()
