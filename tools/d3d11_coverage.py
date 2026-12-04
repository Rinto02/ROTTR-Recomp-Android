#!/usr/bin/env python3
"""R2.4 / S35 / S47: list every D3D11/DXGI entry point with no real body.

The COM proxy forwards each generated vtable slot to the real host object, so a
method only lacks an implementation when this project's own entry point returns
E_NOTIMPL unconditionally. This tool finds those bodies, prints them with their
file and line, and fails when a new one appears that is not in the reviewed
list below. Run it from the repository root:

    python3 tools/d3d11_coverage.py

Exit status: 0 when the set matches the reviewed list, 1 otherwise.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Entry points that are documented as unsupported, with the reason they may
# return E_NOTIMPL. Anything else returning E_NOTIMPL unconditionally is a
# regression: it means a method the game can reach has no body.
REVIEWED = {
    "host_D3D11On12CreateDevice":
        "D3D12 interop: the game must use D3D11 through DXVK",
    "host_DXGIGetDebugInterface1":
        "DXGI debug interface is not shipped in the release build",
    "rottr_dxgi_present":
        "weak fallback used only when no renderer is attached",
}

# Only D3D11/DXGI entry points belong to this audit; unrelated Win32 stubs are
# covered by tools/check_stubs.py.
D3D_NAME = re.compile(r"^(host_(?:D3D|DXGI|CreateDXGI|D3DCompile)\w*|rottr_dxgi_present)$")
CONTROL_FLOW = re.compile(r"\b(if|for|while|switch|#if)\b")

E_NOTIMPL = re.compile(r"return\s+(?:0x80004001u?|kE_NOTIMPL|E_NOTIMPL)\s*;")
COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
FUNCTION = re.compile(
    r"^[ \t]*(?:extern\s+\"C\"\s+)?(?:__attribute__\(\(weak\)\)\s+)?"
    r"(?:uint64_t|uint32_t|int32_t|HRESULT|long)\s+"
    r"(?:\n[^\n]*)?\b(host_\w+|rottr_dxgi_present)\s*\(",
    re.M,
)


def body_of(text, start):
    """Returns the brace-balanced body beginning at or after `start`."""
    open_at = text.find("{", start)
    if open_at < 0:
        return None
    depth = 0
    for index in range(open_at, len(text)):
        char = text[index]
        if char == "{":
            depth += 1
        elif char == "}":
            depth -= 1
            if depth == 0:
                return text[open_at + 1:index]
    return None


def statements(body):
    return [line.strip() for line in COMMENT.sub("", body).splitlines()
            if line.strip()]


def scan():
    findings = []
    for path in sorted((ROOT / "runtime" / "src").rglob("*.cpp")):
        text = path.read_text(encoding="utf-8", errors="replace")
        for match in FUNCTION.finditer(text):
            name = match.group(1)
            if not D3D_NAME.match(name):
                continue
            body = body_of(text, match.end())
            if body is None:
                continue
            lines = statements(body)
            if not lines:
                continue
            # Unsupported when the body has no control flow and its last
            # statement is an E_NOTIMPL return: log/error calls may precede it.
            if not CONTROL_FLOW.search(body) and E_NOTIMPL.fullmatch(lines[-1]):
                line_no = text.count("\n", 0, match.start()) + 1
                findings.append((str(path.relative_to(ROOT)), line_no, name))
    return findings


def main():
    findings = scan()
    found = {name for _, _, name in findings}
    problems = 0

    print("D3D11/DXGI entry points with no real body:")
    for path, line, name in findings:
        reason = REVIEWED.get(name, "UNREVIEWED")
        print(f"  {path}:{line}: {name}  [{reason}]")
    if not findings:
        print("  (none)")

    for name in sorted(REVIEWED.keys() - found):
        print(f"FAIL: {name} is listed as unsupported but no E_NOTIMPL body was found")
        problems += 1
    for name in sorted(found - REVIEWED.keys()):
        print(f"FAIL: {name} returns E_NOTIMPL unconditionally and is not reviewed")
        problems += 1

    print(f"{len(findings)} entry point(s) with no real body, "
          f"{len(REVIEWED)} reviewed")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
