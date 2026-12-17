#!/usr/bin/env python3
"""Report raw float and double keywords in Csound's native source files."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys

from clang import cindex


ROOT = Path(__file__).resolve().parents[1]
C_SUFFIXES = {".c", ".m", ".l", ".lex", ".y"}
SOURCE_SUFFIXES = C_SUFFIXES | {
    ".C", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".mm",
}
VENDOR_DIRS = {"third_party", "vendor", "external", "node_modules", "vcpkg"}
VENDOR_PREFIXES = ("InOut/libmpadec/", "util/SDIF/")
VENDOR_FILES = {"InOut/alphanumcmp.c", "OOps/pffft.c", "Opcodes/tl/fractalnoise.cpp"}
TYPEDEF_HEADER = Path("include/csound_types.h")
TYPEDEF = re.compile(
    rb"^[ \t]*typedef[ \t]+(float(?=[ \t]+cs_float32[ \t]*;)"
    rb"|double(?=[ \t]+cs_float64[ \t]*;))",
    re.MULTILINE,
)

# Libclang tokenizes without expanding macros, so it sees angle-bracket header
# names as separate tokens too. Ignore those spans in header-name contexts.
PP_SPACE = rb"(?:[ \t\f\v]|\\[ \t]*\r?\n|/\*[^\n]*?\*/)*"
HEADER_NAME = re.compile(
    rb"(?:^" + PP_SPACE + rb"(?:#|%:)" + PP_SPACE + rb"(?:include(?:_next)?|import|embed)\b"
    rb"|\b__has_(?:include(?:_next)?|embed)" + PP_SPACE + rb"\("
    rb"|^[ \t]*(?:export[ \t]+)?import\b)"
    + PP_SPACE + rb"(<[^>\r\n]+>)",
    re.MULTILINE,
)
# Check line splices as well, since they can split a keyword across lines.
CANDIDATE = re.compile(rb"\b(?:float|double)\b|\\[ \t]*[\r\n]|\?\?/")
RAW_TYPES = {"float", "double"}

# CXTranslationUnit_SingleFileParse, which the Python bindings do not name.
SINGLE_FILE_PARSE = 0x400


def source_paths(root):
    tracked = subprocess.check_output(["git", "ls-files", "-z"], cwd=root)
    for name in tracked.rstrip(b"\0").split(b"\0"):
        path = Path(os.fsdecode(name))
        if path.suffix not in SOURCE_SUFFIXES and not path.name.endswith(".h.in"):
            continue
        relative = path.as_posix()
        if (VENDOR_DIRS.intersection(path.parts) or relative in VENDOR_FILES
                or relative.startswith(VENDOR_PREFIXES)):
            continue
        yield path


def raw_types(index, root, path):
    source = str(root / path)
    data = (root / path).read_bytes()
    if not CANDIDATE.search(data):
        return

    ignored_spans = [match.span(1) for match in HEADER_NAME.finditer(data)]
    if path == TYPEDEF_HEADER:
        ignored_spans.extend(match.span(1) for match in TYPEDEF.finditer(data))

    # A translation unit gives libclang a source buffer. Raw tokenization
    # reads that buffer, including regions the preprocessor skipped.
    language = ["-x", "c", "-std=c17"] if path.suffix in C_SUFFIXES else [
        "-x", "c++", "-std=c++23",
    ]
    unit = index.parse(
        source,
        args=language + ["-ferror-limit=1", "-Wno-everything"],
        unsaved_files=[(source, data)],
        options=SINGLE_FILE_PARSE | cindex.TranslationUnit.PARSE_SKIP_FUNCTION_BODIES,
    )
    extent = unit.get_extent(source, (0, len(data)))
    for token in unit.get_tokens(extent=extent):
        if token.kind != cindex.TokenKind.KEYWORD:
            continue
        spelling = token.spelling
        if spelling not in RAW_TYPES:
            continue
        location = token.location
        if not any(start <= location.offset < end for start, end in ignored_spans):
            yield location.line, location.column, spelling


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=ROOT)
    parser.add_argument("--libclang", default=os.environ.get("LIBCLANG_LIBRARY_FILE"),
                        help="Path to libclang.so or libclang.dylib")
    args = parser.parse_args()
    if args.libclang:
        cindex.Config.set_library_file(args.libclang)

    root = args.root.resolve()
    paths = list(source_paths(root))
    if not paths:
        raise ValueError("No tracked native source files found")
    index = cindex.Index.create()
    findings = 0
    affected_files = 0
    for path in paths:
        matches = list(raw_types(index, root, path))
        affected_files += bool(matches)
        findings += len(matches)
        for line, column, spelling in matches:
            print(f"{path}:{line}:{column}: error: raw '{spelling}' type. "
                  "Use cs_float or cs_double where appropriate.")

    if findings:
        print(f"Found {findings} raw precision types in {affected_files} of {len(paths)} files.")
        return 1
    print(f"Precision type check passed for {len(paths)} files.")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError,
            cindex.TranslationUnitLoadError, cindex.LibclangError) as error:
        sys.exit(str(error))
