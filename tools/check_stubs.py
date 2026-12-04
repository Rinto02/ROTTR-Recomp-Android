#!/usr/bin/env python3
"""List exported host functions with obvious stub bodies."""

import argparse
import re
from pathlib import Path


EXPORT_RE = re.compile(
    r'\{\s*"(?P<export>[^"]+)"\s*,\s*'
    r"reinterpret_cast<uint64_t>\(&(?P<symbol>[A-Za-z_]\w*)\)\s*\}"
)
SYMBOL_RE = re.compile(r"\b(?P<symbol>host_[A-Za-z_]\w*)\s*\(")


def _skip_trivia(source, index):
    while index < len(source):
        if source[index].isspace():
            index += 1
        elif source.startswith("//", index):
            newline = source.find("\n", index + 2)
            index = len(source) if newline < 0 else newline + 1
        elif source.startswith("/*", index):
            end = source.find("*/", index + 2)
            index = len(source) if end < 0 else end + 2
        else:
            break
    return index


def _matching_delimiter(source, start, opening, closing):
    depth = 0
    index = start
    state = "code"
    while index < len(source):
        char = source[index]
        next_char = source[index + 1] if index + 1 < len(source) else ""
        if state == "line_comment":
            if char == "\n":
                state = "code"
        elif state == "block_comment":
            if char == "*" and next_char == "/":
                state = "code"
                index += 1
        elif state in ("string", "char"):
            if char == "\\":
                index += 1
            elif (state == "string" and char == '"') or (
                state == "char" and char == "'"
            ):
                state = "code"
        elif char == "/" and next_char == "/":
            state = "line_comment"
            index += 1
        elif char == "/" and next_char == "*":
            state = "block_comment"
            index += 1
        elif char == '"':
            state = "string"
        elif char == "'":
            state = "char"
        elif char == opening:
            depth += 1
        elif char == closing:
            depth -= 1
            if depth == 0:
                return index
        index += 1
    return None


def _strip_comments_and_literals(body):
    pattern = re.compile(
        r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'',
        re.DOTALL,
    )
    return pattern.sub(" ", body)


def _definitions(source, relative_path):
    definitions = {}
    for match in SYMBOL_RE.finditer(source):
        open_paren = source.find("(", match.start("symbol"))
        close_paren = _matching_delimiter(source, open_paren, "(", ")")
        if close_paren is None:
            continue
        body_open = _skip_trivia(source, close_paren + 1)
        if body_open >= len(source) or source[body_open] != "{":
            continue
        body_close = _matching_delimiter(source, body_open, "{", "}")
        if body_close is None:
            continue
        line = source.count("\n", 0, match.start("symbol")) + 1
        definitions.setdefault(match.group("symbol"), []).append(
            (relative_path, line, source[body_open + 1 : body_close])
        )
    return definitions


def _stub_reasons(body):
    reasons = []
    code = _strip_comments_and_literals(body)
    if "rottrUnimplemented" in code or re.search(r"\bUNIMPL\b", code):
        reasons.append("UNIMPL")
    remaining = re.sub(r"\(void\)\s*[A-Za-z_]\w*\s*;", "", code)
    remaining = re.sub(r"\breturn\s+0\s*;", "", remaining)
    remaining = re.sub(r"[{}\s;]+", "", remaining)
    if not remaining:
        reasons.append("return 0 only")
    return reasons


def audit_sources(root):
    source_root = Path(root) / "runtime" / "src"
    files = sorted(source_root.rglob("*.cpp"))
    definitions = {}
    exports = []
    for path in files:
        relative = path.relative_to(Path(root)).as_posix()
        source = path.read_text(encoding="utf-8", errors="replace")
        definitions.update(
            {
                name: definitions.get(name, []) + entries
                for name, entries in _definitions(source, relative).items()
            }
        )
        for match in EXPORT_RE.finditer(source):
            exports.append(
                (match.group("export"), match.group("symbol"), relative)
            )

    findings = []
    for export, symbol, export_path in sorted(exports):
        bodies = definitions.get(symbol, [])
        if not bodies:
            findings.append((export, symbol, export_path, "missing definition"))
            continue
        if len(bodies) > 1:
            locations = ", ".join(f"{path}:{line}" for path, line, _ in bodies)
            findings.append((export, symbol, export_path, f"multiple definitions: {locations}"))
        for path, line, body in bodies:
            reasons = _stub_reasons(body)
            if reasons:
                findings.append(
                    (export, symbol, f"{path}:{line}", ", ".join(reasons))
                )
    return findings


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1])
    arguments = parser.parse_args()
    findings = audit_sources(arguments.root)
    if not findings:
        print("No obvious exported host stubs found.")
        return 0
    print("Exported host stub audit:")
    for export, symbol, location, reason in findings:
        print(f"{location}: {export} ({symbol}) [{reason}]")
    print(f"{len(findings)} finding(s); review each against its documented failure behavior.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
