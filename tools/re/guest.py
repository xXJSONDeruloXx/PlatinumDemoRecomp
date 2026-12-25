"""Look into the demo's executable (your own eboot.bin): strings, references and disassembly.

    python guest.py EBOOT str PATTERN          strings matching a regular expression, with their addresses
    python guest.py EBOOT xref ADDRESS...      code that refers to an address (RIP-relative)
    python guest.py EBOOT dis ADDRESS [COUNT]  disassemble, naming the strings that are referred to
    python guest.py EBOOT func ADDRESS         start of the function that holds an address
    python guest.py EBOOT ptr ADDRESS...       data that points to an address (such as vtable slots)
    python guest.py EBOOT at PLACE...          the address that a pointer in the data holds
    python guest.py EBOOT calls PATTERN        calls to imported system functions with a matching name

Addresses are hexadecimal and relative to the image base (the runtime loads the image at 0x800000000).
"""
import re
import struct
import sys
from functools import cached_property
from pathlib import Path

import numpy
from capstone import CS_ARCH_X86, CS_MODE_64, Cs
from capstone.x86 import X86_OP_MEM, X86_REG_RIP


class Image:
    def __init__(self, path):
        data = open(path, "rb").read()
        count = struct.unpack_from("<H", data, 0x18)[0]
        elf = 0x20 + count * 0x20
        self.data = data
        # Fake-signed images keep their segments in the clear; each entry's flags hold its program header index.
        offsets = {}
        for i in range(count):
            flags, offset, _, _ = struct.unpack_from("<4Q", data, 0x20 + i * 0x20)
            if flags & 0x800:
                offsets[(flags >> 20) & 0xFFF] = offset
        phoff, phnum = struct.unpack_from("<Q", data, elf + 0x20)[0], struct.unpack_from("<H", data, elf + 0x38)[0]
        self.segments = []
        self.dynamic = self.dynlib = 0
        for i in range(phnum):
            kind, flags, place, vaddr, _, filesz, _, _ = struct.unpack_from("<IIQQQQQQ", data, elf + phoff + i * 56)
            if kind == 0x61000000 and i in offsets:
                self.dynlib = offsets[i]
                self.dynamic += offsets[i] - place  # The dynamic table is listed earlier and lies in here.
            if kind == 2:
                self.dynamic, self.dynamic_size = place, filesz
            if kind in (1, 0x61000010) and i in offsets:
                self.segments.append((vaddr, filesz, offsets[i], flags & 1))

    def read(self, address, size):
        for vaddr, length, offset, _ in self.segments:
            if vaddr <= address < vaddr + length:
                start = offset + address - vaddr
                return self.data[start:start + min(size, vaddr + length - address)]
        return b""

    def text(self, address):
        raw = self.read(address, 100).split(b"\0")[0]
        return raw.decode() if len(raw) > 3 and re.fullmatch(rb"[\x20-\x7e]+", raw) else None

    def strings(self, pattern):
        for vaddr, length, offset, _ in self.segments:
            for match in re.finditer(rb"[\x20-\x7e]{4,}", self.data[offset:offset + length]):
                if re.search(pattern, match.group().decode()):
                    yield vaddr + match.start(), match.group().decode()

    @cached_property
    def code(self):
        return next(s for s in self.segments if s[3])

    def xrefs(self, target):
        """Every position whose 32-bit displacement reaches the target, for 0 to 4 immediate bytes after it."""
        vaddr, length, offset, _ = self.code
        found = set()
        for shift in range(4):
            words = numpy.frombuffer(self.data, "<i4", (length - shift) // 4, offset + shift).astype("i8")
            places = numpy.arange(len(words), dtype="i8") * 4 + shift + vaddr
            for tail in (0, 1, 4):
                found.update((places[places + 4 + tail + words == target]).tolist())
        return sorted(found)

    def imports(self):
        """Address of the pointer the loader fills in, and the hashed name, for each imported function."""
        tags = {}
        for tag, value in struct.iter_unpack("<QQ", self.data[self.dynamic:self.dynamic + self.dynamic_size]):
            if tag == 0:
                break
            tags[tag] = value
        relocations, size = self.dynlib + tags[0x61000029], tags[0x6100002D]
        symbols, names = self.dynlib + tags[0x61000039], self.dynlib + tags[0x61000035]
        for place, info, _ in struct.iter_unpack("<QQq", self.data[relocations:relocations + size]):
            name = names + struct.unpack_from("<I", self.data, symbols + (info >> 32) * 24)[0]
            yield place, self.data[name:name + 11].decode()

    @cached_property
    def pointers(self):
        """Pointers in the data that the loader relocates: place -> address."""
        tags = {}
        for tag, value in struct.iter_unpack("<QQ", self.data[self.dynamic:self.dynamic + self.dynamic_size]):
            if tag == 0:
                break
            tags[tag] = value
        relocations, size = self.dynlib + tags[0x6100002F], tags[0x61000031]
        return {place: addend for place, info, addend in struct.iter_unpack("<QQq", self.data[relocations:relocations + size])
                if info & 0xFFFFFFFF == 8}

    def calls(self, pointer):
        """Calls and jumps to an import, through its `jmp [rip+pointer]` stub."""
        stubs = [place - 2 for place in self.xrefs(pointer) if self.read(place - 2, 2) == b"\xff\x25"]
        return [place - 1 for stub in stubs for place in self.xrefs(stub) if self.read(place - 1, 1) in b"\xe8\xe9"]

    def function(self, address):
        """Functions start with push rbp; mov rbp, rsp on a 16 byte boundary."""
        at = address & ~15
        while at > self.code[0]:
            if self.read(at, 4) == b"\x55\x48\x89\xe5":
                return at
            at -= 16
        return None

    def disassemble(self, address, count):
        engine = Cs(CS_ARCH_X86, CS_MODE_64)
        engine.detail = True
        for ins in engine.disasm(self.read(address, count * 15), address, count):
            note = ""
            for op in ins.operands:
                if op.type == X86_OP_MEM and op.mem.base == X86_REG_RIP:
                    where = ins.address + ins.size + op.mem.disp
                    text = self.text(where)
                    note = f"  ; {where:x}" + (f' "{text}"' if text else "")
            yield f"{ins.address:x}  {ins.mnemonic} {ins.op_str}{note}"


def main():
    image, command, args = Image(sys.argv[1]), sys.argv[2], sys.argv[3:]
    if command == "str":
        for address, text in image.strings(args[0]):
            print(f"{address:x}  {text[:160]}")
    elif command == "xref":
        for arg in args:
            for place in image.xrefs(int(arg, 16)):
                function = image.function(place)
                print(f"{arg}: {place - 3:x} in function {function:x}" if function else f"{arg}: {place - 3:x}")
    elif command == "dis":
        print("\n".join(image.disassemble(int(args[0], 16), int(args[1]) if len(args) > 1 else 40)))
    elif command == "calls":
        names = {}
        for file in (Path(__file__).parents[2] / "runtime/src/core/libraries").rglob("*.cpp"):
            text = file.read_text("utf-8")
            for name, nid in re.findall(r'Export<&(?:\w+::)*(\w+)[^;]*?\("([^"]{11})"', text):
                names[nid] = name
        for pointer, nid in image.imports():
            name = names.get(nid, nid)
            if re.search(args[0], name):
                found = [f"{call:x} (in {image.function(call) or 0:x})" for call in image.calls(pointer)]
                print(f"{name}: {', '.join(found) or 'no direct calls'}")
    elif command == "ptr":
        for arg in args:
            places = [f"{place:x}" for place, address in image.pointers.items() if address == int(arg, 16)]
            print(f"{arg}: {' '.join(places) or 'no pointers'}")
    elif command == "at":
        for arg in args:
            print(f"{arg}: {image.pointers.get(int(arg, 16), 0):x}")
    elif command == "func":
        print(f"{image.function(int(args[0], 16)):x}")


if __name__ == "__main__":
    main()
