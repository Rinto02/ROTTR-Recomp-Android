#!/usr/bin/env python3
# F2: Guest COM thunk generator.
#
# Parses mingw-w64 d3d11*.h / dxgi*.h (and d3dcommon.h) for the C vtable blocks
# `typedef struct <Name>Vtbl { ... } <Name>Vtbl;` and emits:
#   * a metadata table: interface, method name, slot index, argument kinds
#     (value / float / in-pointer / out-pointer / string / interface-in/out /
#     array+count), Win64 register-argument count, and stack argument kinds
#     with callee-entry offsets ([rsp+0x28] onward), and
#   * one C++ thunk per method, `com_thunk_<iface>_<method>(thisPtr, r1..r8)`,
#     that forwards the raw Win64 argument words to the host
#     `rottr_com_dispatch(ifaceId, slot, thisPtr, r1..r8)`.
#
# The Win64->AAPCS64 register/stack marshalling and the nested-pointer fixups
# live in the proxy runtime (F3); this generator produces the coverage tables
# and the per-method entry points that the proxy installs into guest vtables.
#
# Usage:
#   gen_com_thunks.py --headers-dir bin_input --out-dir build/generated \
#       [--headers d3d11.h dxgi.h ...]
#
# The script can emit empty tables when invoked directly without headers; the
# CMake configure path detects that case first and warns before skipping it.

import argparse
import os
import re
import sys

# Argument kind codes (kept in sync with the C++ enum in the generated header).
K_VALUE = 0
K_FLOAT = 1
K_IN = 2
K_OUT = 3
K_STRING = 4
K_IFACE_IN = 5
K_IFACE_OUT = 6
K_ARRAY = 7

MAX_ARG_COUNT = 16
WIN64_REGISTER_ARG_COUNT = 4
WIN64_FIRST_STACK_ARG_OFFSET = 0x28
WIN64_STACK_ARG_SIZE = 8

DEFAULT_HEADERS = [
    "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h",
    "d3d11shader.h", "d3d11sdklayers.h", "d3dcommon.h",
    "dxgi.h", "dxgi1_2.h", "dxgi1_3.h", "dxgi1_4.h", "dxgi1_5.h", "dxgi1_6.h",
]

VTBL_RE = re.compile(r"typedef\s+struct\s+(\w+)Vtbl\s*\{(.*?)\}\s*\1Vtbl\s*;", re.S)
IID_RE = re.compile(
    r"DEFINE_GUID\s*\(\s*IID_(\w+)\s*,\s*([^)]+)\)", re.S)
METHOD_RE = re.compile(
    r"([A-Za-z_][\w\s\*]*?)\s*\(\s*STDMETHODCALLTYPE\s*\*\s*(\w+)\s*\)\s*\(([^;]*?)\)\s*;",
    re.S)


def split_args(argstr):
    argstr = argstr.strip()
    if not argstr or argstr == "void":
        return []
    out, depth, cur = [], 0, ""
    for ch in argstr:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def classify(param):
    p = param.strip()
    if not p:
        return K_VALUE
    # Strip default value.
    if "=" in p:
        p = p.split("=", 1)[0].strip()
    low = p.lower()
    is_const = "const" in low
    # `T* *p` and `T * *p` mean the same as `T **p`; normalise before the
    # double-pointer tests below.
    p = re.sub(r"\*\s+\*", "**", p)
    # String pointer types.
    if any(t in p for t in ("LPCSTR", "LPCWSTR", "LPSTR", "LPWSTR", "char *", "char*", "WCHAR *", "WCHAR*")):
        return K_STRING
    # Interface pointer out: only a real COM interface (<Iface> **). A plain
    # void ** or T ** is an ordinary out parameter (for example
    # ID3D11DeviceContext::Map's void **ppData) and must not be wrapped as an
    # interface by the COM proxy.
    if "**" in p:
        if re.search(
                r"\b(?:IUnknown|IClassFactory|IStream|ID3D\w*|IDXGI\w*)\s*\*\s*\*",
                p):
            return K_IFACE_OUT
        return K_OUT
    # COM interface pointers are input objects unless passed by double pointer.
    if "*" in p and re.search(
            r"\b(?:IUnknown|IClassFactory|IStream|ID3D\w*|IDXGI\w*)\s*\*",
            p):
        return K_IFACE_IN
    # Generic pointer arguments.
    if "*" in p:
        if is_const:
            # const T* -> in-pointer (REFIID/REFGUID arrive as pointers too).
            return K_IN
        # Non-const single pointer: out/in-out struct.
        return K_OUT
    # Plain value (int, float, enum, handle). Floats are rare in these APIs.
    if "float" in low:
        return K_FLOAT
    return K_VALUE


def classify_argument(param):
    """Public helper used by tests/test_com_gen.py."""
    return classify(param)


def parse_header(path):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    # Remove block comments to avoid matching commented-out methods.
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    result = []
    for m in VTBL_RE.finditer(text):
        iface = m.group(1)
        body = m.group(2)
        slot = 0
        for mm in METHOD_RE.finditer(body):
            name = mm.group(2)
            args = split_args(mm.group(3))
            kinds = [K_VALUE] + [classify(a) for a in args[1:]]  # args[0] is `This`
            result.append((iface, name, slot, kinds))
            slot += 1
    return result


def parse_iids(path):
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        text = f.read()
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    result = {}
    for match in IID_RE.finditer(text):
        fields = split_args(match.group(2))
        if len(fields) != 11:
            continue
        try:
            values = [int(re.sub(r"[uUlL]+$", "", field.strip()), 0)
                      for field in fields]
        except ValueError:
            continue
        data1, data2, data3 = values[:3]
        guid_bytes = (
            [(data1 >> (8 * i)) & 0xff for i in range(4)] +
            [(data2 >> (8 * i)) & 0xff for i in range(2)] +
            [(data3 >> (8 * i)) & 0xff for i in range(2)] +
            values[3:]
        )
        if len(guid_bytes) == 16 and all(0 <= value <= 0xff
                                         for value in guid_bytes):
            result[match.group(1)] = guid_bytes
    return result


def cident(name):
    return re.sub(r"\W", "_", name)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--headers-dir", required=True)
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--headers", nargs="*", default=None)
    args = ap.parse_args()

    headers = args.headers if args.headers else DEFAULT_HEADERS
    methods = []
    seen = set()
    iids = {}
    for h in headers:
        path = os.path.join(args.headers_dir, h)
        if not os.path.exists(path):
            continue
        for iface, name, slot, kinds in parse_header(path):
            key = (iface, name)
            if key in seen:
                continue
            seen.add(key)
            methods.append((iface, name, slot, kinds))
        for iface, guid_bytes in parse_iids(path).items():
            iids.setdefault(iface, guid_bytes)

    os.makedirs(args.out_dir, exist_ok=True)
    write_header(args.out_dir, methods)
    write_source(args.out_dir, methods, iids)
    write_host_thunks(args.out_dir, methods)
    print("gen_com_thunks: %d methods across %d interfaces"
          % (len(methods), len({m[0] for m in methods})))


def write_header(out_dir, methods):
    ifaces = sorted({m[0] for m in methods})
    lines = [
        "// Generated by tools/gen_com_thunks.py. Do not edit.",
        "#pragma once",
        "#include <cstdint>",
        "#include <cstddef>",
        "",
        "namespace rottr {",
        "",
        "enum ComArgKind : uint8_t {",
        "  COM_ARG_VALUE = 0, COM_ARG_FLOAT = 1, COM_ARG_IN = 2,",
        "  COM_ARG_OUT = 3, COM_ARG_STRING = 4, COM_ARG_IFACE_IN = 5,",
        "  COM_ARG_IFACE_OUT = 6, COM_ARG_ARRAY = 7,",
        "};",
        "",
        "struct ComMethodMeta {",
        "  const char* iface;",
        "  const char* name;",
        "  uint32_t slot;",
        "  uint8_t argCount;          // total arguments, including This",
        "  uint8_t registerArgCount;  // first four Win64 argument registers",
        "  uint8_t stackArgCount;",
        "  uint8_t argKinds[16];       // all arguments, including stack arguments",
        "  uint16_t stackArgOffsets[12]; // offsets from callee-entry RSP",
        "  uint8_t stackArgKinds[12];",
        "};",
        "",
        "struct ComIfaceIid {",
        "  const char* iface;",
        "  uint8_t bytes[16];",
        "};",
        "",
        "extern const ComIfaceIid kComIfaceIids[];",
        "extern const size_t kComIfaceIidCount;",
        "",
        "extern const ComMethodMeta kComMethodTable[];",
        "extern const size_t kComMethodCount;",
        "",
        "typedef uint64_t (*ComThunkFn)(",
        "    uint64_t thisPtr, uint64_t r1, uint64_t r2, uint64_t r3,",
        "    uint64_t r4, uint64_t r5, uint64_t r6, uint64_t r7,",
        "    uint64_t r8, uint64_t r9, uint64_t r10, uint64_t r11,",
        "    uint64_t r12, uint64_t r13, uint64_t r14, uint64_t r15,",
        "    uint64_t xmm0, uint64_t xmm1, uint64_t xmm2, uint64_t xmm3);",
        "extern const ComThunkFn kComThunkTable[];",
        "",
        "// S34: native (AAPCS64) entry points for guest-implemented interfaces.",
        "// Each one takes the same number of integer parameters as the COM",
        "// method (This plus its arguments) and forwards them to",
        "// rottr_com_guest_dispatch, which calls the guest vtable slot.",
        "// Entries are cast to the host code's typed function pointer at use.",
        "extern const void* kComHostThunkTable[];",
        "",
        "uint64_t rottr_com_guest_dispatch(uint32_t ifaceId, uint32_t slot,",
        "                                  uint64_t hostObject,",
        "                                  const uint64_t* args, uint32_t argCount);",
        "",
        "// Host dispatch implemented by the COM proxy runtime (F3).",
        "uint64_t rottr_com_dispatch(uint32_t ifaceId, uint32_t slot,",
        "                            uint64_t thisPtr, uint64_t r1, uint64_t r2,",
        "                            uint64_t r3, uint64_t r4, uint64_t r5,",
        "                            uint64_t r6, uint64_t r7, uint64_t r8,",
        "                            uint64_t r9, uint64_t r10, uint64_t r11,",
        "                            uint64_t r12, uint64_t r13, uint64_t r14,",
        "                            uint64_t r15, uint64_t xmm0, uint64_t xmm1,",
        "                            uint64_t xmm2, uint64_t xmm3);",
        "",
        "}  // namespace rottr",
        "",
    ]
    # Interface id enum.
    lines.append("namespace rottr {")
    lines.append("enum ComIfaceId : uint32_t {")
    for i, iface in enumerate(ifaces):
        lines.append("  kIface_%s = %d," % (cident(iface), i))
    lines.append("};")
    lines.append("")
    lines.append("extern const char* const kComIfaceNames[];")
    lines.append("extern const uint32_t kComIfaceCount;")
    lines.append("}  // namespace rottr")
    lines.append("")
    with open(os.path.join(out_dir, "com_thunks_gen.h"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def write_source(out_dir, methods, iids):
    lines = [
        "// Generated by tools/gen_com_thunks.py. Do not edit.",
        '#include "com_thunks_gen.h"',
        "",
        "namespace rottr {",
        "",
        "const ComMethodMeta kComMethodTable[] = {",
    ]
    for iface, name, slot, kinds in methods:
        count = min(len(kinds), MAX_ARG_COUNT)
        padded = list(kinds[:MAX_ARG_COUNT]) + [K_VALUE] * (MAX_ARG_COUNT - count)
        register_count = min(count, WIN64_REGISTER_ARG_COUNT)
        stack_count = max(0, count - WIN64_REGISTER_ARG_COUNT)
        stack_kinds = list(kinds[WIN64_REGISTER_ARG_COUNT:WIN64_REGISTER_ARG_COUNT + 12])
        stack_kinds += [K_VALUE] * (12 - len(stack_kinds))
        stack_offsets = [
            WIN64_FIRST_STACK_ARG_OFFSET + i * WIN64_STACK_ARG_SIZE
            for i in range(stack_count)
        ]
        stack_offsets += [0] * (12 - len(stack_offsets))
        arr = ", ".join(str(k) for k in padded)
        stack_kind_arr = ", ".join(str(k) for k in stack_kinds)
        stack_offset_arr = ", ".join("0x%02X" % offset for offset in stack_offsets)
        lines.append('  {"%s", "%s", %d, %d, %d, %d, {%s}, {%s}, {%s}},' % (
            iface, name, slot, count, register_count, stack_count,
            arr, stack_offset_arr, stack_kind_arr))
    lines.append("};")
    lines.append("")
    lines.append("const size_t kComMethodCount = %d;" % len(methods))
    lines.append("")
    ifaces = sorted({m[0] for m in methods})
    lines.append("const char* const kComIfaceNames[] = {")
    for iface in ifaces:
        lines.append('  "%s",' % iface)
    lines.append("};")
    lines.append("const uint32_t kComIfaceCount = %d;" % len(ifaces))
    lines.append("")
    lines.append("const ComIfaceIid kComIfaceIids[] = {")
    emitted_iids = 0
    for iface in ifaces:
        guid_bytes = iids.get(iface)
        if guid_bytes is None:
            continue
        byte_list = ", ".join("0x%02x" % value for value in guid_bytes)
        lines.append('  {"%s", {%s}},' % (iface, byte_list))
        emitted_iids += 1
    if emitted_iids == 0:
        lines.append("  {nullptr, {0}},")
    lines.append("};")
    lines.append("const size_t kComIfaceIidCount = %d;" % emitted_iids)
    lines.append("")
    # Per-method thunks.
    for iface, name, slot, kinds in methods:
        lines.append("extern \"C\" uint64_t com_thunk_%s_%s("
                     % (cident(iface), cident(name)))
        lines.append("    uint64_t thisPtr, uint64_t r1, uint64_t r2, uint64_t r3,")
        lines.append("    uint64_t r4, uint64_t r5, uint64_t r6, uint64_t r7,")
        lines.append("    uint64_t r8, uint64_t r9, uint64_t r10, uint64_t r11,")
        lines.append("    uint64_t r12, uint64_t r13, uint64_t r14, uint64_t r15,")
        lines.append("    uint64_t xmm0, uint64_t xmm1, uint64_t xmm2, uint64_t xmm3) {")
        lines.append("  return rottr_com_dispatch(kIface_%s, %dU, thisPtr,"
                     % (cident(iface), slot))
        lines.append("                            r1, r2, r3, r4, r5, r6, r7, r8,")
        lines.append("                            r9, r10, r11, r12, r13, r14, r15,")
        lines.append("                            xmm0, xmm1, xmm2, xmm3);")
        lines.append("}")
        lines.append("")
    # Thunk pointer table (parallel to kComMethodTable).
    lines.append("const ComThunkFn kComThunkTable[] = {")
    for iface, name, slot, kinds in methods:
        lines.append("  &com_thunk_%s_%s," % (cident(iface), cident(name)))
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace rottr")
    lines.append("")
    with open(os.path.join(out_dir, "com_thunks_gen.cpp"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines))


def write_host_thunks(out_dir, methods):
    """Native AAPCS64 thunks that let host code call a guest implementation.

    The signatures deliberately use uint64_t for every argument. D3D11, DXGI
    and ID3DInclude methods carry no float arguments; the runtime checks the
    metadata and refuses (E_NOTIMPL) instead of misreading an FP register.
    """
    lines = [
        "// Generated by tools/gen_com_thunks.py. Do not edit.",
        '#include "com_thunks_gen.h"',
        "",
        "namespace rottr {",
        "",
    ]
    for iface, name, slot, kinds in methods:
        count = min(len(kinds), MAX_ARG_COUNT)
        params = ["uint64_t self"]
        values = ["self"]
        for i in range(1, count):
            params.append("uint64_t a%d" % i)
            values.append("a%d" % i)
        lines.append('extern "C" uint64_t com_host_thunk_%s_%s(%s) {'
                     % (cident(iface), cident(name), ", ".join(params)))
        lines.append("  const uint64_t args[%d] = {%s};"
                     % (count, ", ".join(values)))
        lines.append("  return rottr_com_guest_dispatch(kIface_%s, %dU, self,\n"
                     "                                args, %dU);"
                     % (cident(iface), slot, count))
        lines.append("}")
        lines.append("")
    lines.append("const void* kComHostThunkTable[] = {")
    for iface, name, slot, kinds in methods:
        lines.append("  reinterpret_cast<const void*>(&com_host_thunk_%s_%s),"
                     % (cident(iface), cident(name)))
    lines.append("};")
    lines.append("")
    lines.append("}  // namespace rottr")
    lines.append("")
    with open(os.path.join(out_dir, "com_host_thunks_gen.cpp"), "w",
              encoding="utf-8") as f:
        f.write("\n".join(lines))


if __name__ == "__main__":
    main()