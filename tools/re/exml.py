"""Print a level file of the engine (.exml, taken out of an archive with earc.py) as text.

    python exml.py FILE [PATTERN]     the elements whose path or a value matches a regular expression
"""
import re
import struct
import sys
from pathlib import Path


class Document:
    def __init__(self, data):
        self.data = data
        if data[:4] != b"XMB\0":
            raise SystemExit("not a level file of the engine")
        (self.elements, self.attributes, self.strings, self.element_index, self.attribute_index,
         self.variants, self.root) = struct.unpack_from("<I4xI4xI4xI4xI4xI4xI", data, 8)

    def text(self, offset):
        start = self.strings + offset
        return self.data[start:self.data.index(b"\0", start)].decode("utf-8", "replace")

    def value(self, index):
        return self.text(struct.unpack_from("<I", self.data, self.variants + 24 * index + 4)[0])

    def element(self, index):
        fields = struct.unpack_from("<Q6I", self.data, self.elements + 32 * index)
        _, first_attribute, attributes, first_child, children, name, value = fields
        found = {}
        for i in range(attributes):
            at = struct.unpack_from("<I", self.data, self.attribute_index + 4 * (first_attribute + i))[0]
            _, key, variant = struct.unpack_from("<QII", self.data, self.attributes + 16 * at)
            found[self.text(key)] = self.value(variant)
        inside = struct.unpack_from(f"<{children}I", self.data, self.element_index + 4 * first_child)
        return self.text(name), found, self.value(value), inside


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    document = Document(Path(sys.argv[1]).read_bytes())
    pattern = re.compile(sys.argv[2] if len(sys.argv) > 2 else "", re.I)

    def show(index, path):
        name, attributes, value, inside = document.element(index)
        path = f"{path}/{attributes.get('name', name)}"
        line = f"{path}  {value}" + "".join(f"  {k}={v}" for k, v in attributes.items() if k != "name")
        if pattern.search(line):
            print(line)
        for child in inside:
            show(child, path)

    show(document.root, "")


if __name__ == "__main__":
    main()
