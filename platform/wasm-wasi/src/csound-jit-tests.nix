# Build Csound for browsers with its JIT compiler, and run the JIT tests in Node.js.
{
  system ? builtins.currentSystem,
  pkgs ? import <nixpkgs> {inherit system;},
}:
(import ./csound.nix {
  inherit system pkgs;
  moduleKind = "browser";
  useJit = true;
}).overrideAttrs (old: {
  pname = "csound-wasm-jit-tests";
  nativeBuildInputs = old.nativeBuildInputs ++ [pkgs.buildPackages.nodejs];
  buildPhase = ''
    runHook preBuild
    cmake --build . --parallel "$NIX_BUILD_CORES" --target csound-bin
    bash ../tests/c/jit_wasm/build.sh . ${pkgs.gtest.src}/googletest -lsndfile -lsamplerate
    runHook postBuild
  '';
  installPhase = ''
    runHook preInstall
    mkdir -p "$out"
    if ! node ../tests/c/jit_wasm/run.mjs jit_wasm/tests.wasm '*' "$NIX_BUILD_CORES" > "$out/results.txt"; then
      cat "$out/results.txt"
      exit 1
    fi
    cat "$out/results.txt"
    runHook postInstall
  '';
  postInstall = "";
})
