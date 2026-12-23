import functools
import struct
import sys
from pathlib import Path

class Image:
    def __init__(self, path):
        self.data = path.read_bytes()
        pe = self.unpack("<I", 0x3c)[0]
        if self.data[pe:pe+4] != b"PE\0\0":
            raise ValueError(f"{path} has no PE header")
        _, count, _, _, _, optional_size, _ = self.unpack("<HHIIIHH", pe + 4)
        optional = pe + 24
        self.bits = 64 if self.unpack("<H", optional)[0] == 0x20b else 32
        self.directories = optional + (112 if self.bits == 64 else 96)
        self.subsystem_version = self.unpack("<HH", optional + 48)
        self.sections = []
        for n in range(count):
            offset = optional + optional_size + 40*n
            self.sections.append(self.unpack("<IIII", offset + 8))

    def unpack(self, layout, offset):
        return struct.unpack_from(layout, self.data, offset)

    def off(self, rva):
        for size, base, size_on_disk, disk in self.sections:
            if base <= rva < base + max(size, size_on_disk):
                return disk + rva - base
        return rva

    def cstring(self, offset):
        return self.data[offset:self.data.index(b"\x00", offset)].decode("ascii")

    def directory(self, n):
        return self.unpack("<II", self.directories + 8*n)

    def imports(self):
        rva, size = self.directory(1)
        if not (rva and size):
            return
        offset = self.off(rva)
        while True:
            original, _, _, mod, thunk = self.unpack("<IIIII", offset)
            if not mod:
                break
            dll = self.cstring(self.off(mod)).lower()
            ptr = self.off(original or thunk)
            while True:
                ordinal_or_ptr = self.unpack("<Q" if self.bits == 64 else "<I", ptr)[0]
                if not ordinal_or_ptr:
                    break
                ordinal_flag = 1 << (self.bits - 1)
                name = (ordinal_or_ptr & 0xffff if ordinal_or_ptr & ordinal_flag
                        else self.cstring(self.off(ordinal_or_ptr) + 2))
                yield dll, name
                ptr += self.bits // 8
            offset += 20

    def exports(self):
        rva, size = self.directory(0)
        if not (rva and size):
            return {}
        offset = self.off(rva)
        base, functions, names, func_table, name_table, index_table = self.unpack(
            "<IIIIII", offset + 16)
        found = {}
        for n in range(functions):
            address = self.unpack("<I", self.off(func_table) + 4*n)[0]
            if address:
                found[base + n] = (
                    self.cstring(self.off(address)) if rva <= address < rva + size else None)
        for n in range(names):
            name = self.cstring(self.off(self.unpack("<I", self.off(name_table) + 4*n)[0]))
            ordinal = base + self.unpack("<H", self.off(index_table) + 2*n)[0]
            if ordinal in found:
                found[name] = found[ordinal]
        return found

roots = [Path(p) for p in sys.argv[1].split(";")]
@functools.lru_cache(maxsize=None)
def locate(dll):
    return next((root / dll for root in roots if (root / dll).is_file()), None)

@functools.lru_cache(maxsize=None)
def exports(dll):
    return Image(dll).exports()

def missing(module, symbol, visited=frozenset()):
    dll = locate(module)
    if dll is None:
        return f"{module} absent from audit inputs"
    symbols = exports(dll)
    if symbol not in symbols:
        return f"{module} lacks {symbol}"
    target = symbols[symbol]
    if not target:
        return None
    if (module, symbol) in visited:
        return "forwarder cycle"
    library, entry = target.rsplit(".", 1)
    if entry.startswith("#"):
        entry = int(entry[1:])
    return missing(library.lower() + ".dll", entry, visited | {(module, symbol)})

fail = False
for path in map(Path, sys.argv[2:]):
    image = Image(path)
    imports = list(dict.fromkeys(image.imports()))
    print(f"{path.name} ({image.bits}-bit), subsystem {image.subsystem_version}, {len(imports)} direct imports")
    problems = []
    for module, symbol in imports:
        issue = missing(module, symbol)
        if issue:
            problems.append(f"{module}!{symbol}: {issue}")
    for problem in problems:
        print("  " + problem)
    fail |= bool(problems)
    if not problems:
        print("  All static imports and their export forwarders resolved.")
sys.exit(int(fail))
