#!/usr/bin/env python3
"""Offline Windows host/PE/exit status diagnostic; does not execute inspected files."""
import argparse
import ctypes
import io
import json
import os
import struct
import sys
import unittest

MACHINES = {
    0x0000: "UNKNOWN",
    0x014c: "x86",
    0x8664: "x64",
    0xaa64: "arm64",
    0xa641: "arm64ec",
    0xa64e: "arm64x",
}
STATUS = {0xc0000028: "STATUS_BAD_STACK"}

def machine_name(value):
    return MACHINES.get(value, f"unknown_0x{value:04x}")

def parse_pe(stream):
    header = stream.read(64)
    if len(header) != 64 or header[:2] != b"MZ":
        raise ValueError("invalid_dos_header")
    offset = struct.unpack_from("<I", header, 60)[0]
    if offset < 64:
        raise ValueError("invalid_pe_offset")
    stream.seek(0, os.SEEK_END)
    if offset > stream.tell() - 24:
        raise ValueError("truncated_pe_header")
    stream.seek(offset)
    coff = stream.read(24)
    if len(coff) != 24 or coff[:4] != b"PE\0\0":
        raise ValueError("invalid_pe_signature")
    machine = struct.unpack_from("<H", coff, 4)[0]
    return {"machine": machine_name(machine), "machine_id": f"0x{machine:04x}"}

def classify_process(native, process):
    return {
        "native_machine": machine_name(native),
        "process_machine": machine_name(process or native),
        "wow64": process != 0 if native != 0 else None,
    }

def host_arch():
    if os.name != "nt":
        return {"status": "not_windows"}
    try:
        from ctypes import wintypes
        kernel = ctypes.WinDLL("kernel32", use_last_error=True)
        current = kernel.GetCurrentProcess
        current.argtypes = []
        current.restype = wintypes.HANDLE
        fn = kernel.IsWow64Process2
        fn.argtypes = [wintypes.HANDLE, ctypes.POINTER(ctypes.c_ushort), ctypes.POINTER(ctypes.c_ushort)]
        fn.restype = wintypes.BOOL
        process, native = ctypes.c_ushort(), ctypes.c_ushort()
        if not fn(current(), ctypes.byref(process), ctypes.byref(native)):
            return {"status": "api_failed", "win32_error": ctypes.get_last_error()}
        return {"status": "ok", **classify_process(native.value, process.value)}
    except (AttributeError, OSError):
        return {"status": "api_unavailable"}

def exit_status(raw):
    value = int(raw, 16 if raw.lower().startswith(("0x", "-0x", "+0x")) else 10)
    if not -(1 << 31) <= value < (1 << 32):
        raise ValueError("outside_32bit_range")
    unsigned = value & 0xffffffff
    return {"unsigned": unsigned, "hex": f"0x{unsigned:08x}", "symbol": STATUS.get(unsigned)}

def inspect_path(path, index):
    # Return an input index, never a filesystem path or raw exception.
    try:
        if not os.path.isfile(path):
            return {"index": index, "status": "not_regular_file"}
        with open(path, "rb") as stream:
            return {"index": index, "status": "ok", **parse_pe(stream)}
    except ValueError as exc:
        return {"index": index, "status": "invalid_pe", "reason": str(exc)}
    except OSError:
        return {"index": index, "status": "read_failed"}

def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pe", action="append", default=[], metavar="FILE",
                        help="Read an executable/DLL header; never launch the file.")
    parser.add_argument("--exit-code", help="Decimal (signed or unsigned) or hex.")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        suite = unittest.defaultTestLoader.loadTestsFromTestCase(Tests)
        return 0 if unittest.TextTestRunner(verbosity=2).run(suite).wasSuccessful() else 1
    try:
        status = exit_status(args.exit_code) if args.exit_code is not None else None
    except (ValueError, OverflowError):
        parser.error("exit code must be a valid 32-bit value")
    result = {"schema": 1, "host": host_arch(), "images": [
        inspect_path(path, index) for index, path in enumerate(args.pe, start=1)
    ], "exit_status": status}
    print(json.dumps(result, ensure_ascii=True, indent=2))
    return 0 if all(item["status"] == "ok" for item in result["images"]) else 2

def fixture(machine, offset=64):
    # Deliberately synthetic header; not an executable.
    data = bytearray(offset + 24)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 60, offset)
    data[offset:offset+4] = b"PE\0\0"
    struct.pack_into("<H", data, offset+4, machine)
    return bytes(data)

class Tests(unittest.TestCase):
    def test_arm64(self):
        self.assertEqual(parse_pe(io.BytesIO(fixture(0xaa64)))["machine"], "arm64")
    def test_x64(self):
        self.assertEqual(parse_pe(io.BytesIO(fixture(0x8664)))["machine"], "x64")
    def test_x86(self):
        self.assertEqual(parse_pe(io.BytesIO(fixture(0x014c)))["machine"], "x86")
    def test_hybrid(self):
        self.assertEqual(parse_pe(io.BytesIO(fixture(0xa641)))["machine"], "arm64ec")
        self.assertEqual(parse_pe(io.BytesIO(fixture(0xa64e)))["machine"], "arm64x")
    def test_unknown(self):
        self.assertEqual(parse_pe(io.BytesIO(fixture(0xabcd)))["machine"], "unknown_0xabcd")
    def test_truncated(self):
        with self.assertRaisesRegex(ValueError, "truncated_pe_header"):
            parse_pe(io.BytesIO(fixture(0xaa64)[:-1]))
    def test_not_pe(self):
        with self.assertRaisesRegex(ValueError, "invalid_dos_header"):
            parse_pe(io.BytesIO(b"not a PE"))
    def test_bad_offset(self):
        data = bytearray(fixture(0xaa64))
        struct.pack_into("<I", data, 60, 12)
        with self.assertRaisesRegex(ValueError, "invalid_pe_offset"):
            parse_pe(io.BytesIO(data))
        struct.pack_into("<I", data, 60, 0xffffffff)
        with self.assertRaisesRegex(ValueError, "truncated_pe_header"):
            parse_pe(io.BytesIO(data))
    def test_wrong_signature(self):
        data = bytearray(fixture(0xaa64))
        data[64:68] = b"ELF!"
        with self.assertRaisesRegex(ValueError, "invalid_pe_signature"):
            parse_pe(io.BytesIO(data))
    def test_process_native_vs_emulated(self):
        self.assertEqual(classify_process(0xaa64, 0)["process_machine"], "arm64")
        self.assertEqual(classify_process(0xaa64, 0x8664)["process_machine"], "x64")
        self.assertTrue(classify_process(0xaa64, 0x8664)["wow64"])
        self.assertFalse(classify_process(0xaa64, 0)["wow64"])
    def test_exit_status(self):
        expected = {"unsigned": 3221225512, "hex": "0xc0000028", "symbol": "STATUS_BAD_STACK"}
        for value in ("3221225512", "-1073741784", "0xC0000028"):
            self.assertEqual(exit_status(value), expected)
    def test_unknown_exit(self):
        self.assertIsNone(exit_status("1")["symbol"])
        with self.assertRaises(ValueError):
            exit_status("4294967296")

if __name__ == "__main__":
    sys.exit(main())
