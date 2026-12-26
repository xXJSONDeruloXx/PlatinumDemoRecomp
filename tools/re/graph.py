"""Print the nodes of a level file of the engine (.exml, see exml.py), and what they trigger.

    python graph.py FILE [PATTERN]     only the nodes with a line that matches a regular expression
"""
import re
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

# What every node has, and says nothing about it.
DULL = re.compile(r"/(presetFilePath_|positionX|positionY|comment_|isBrowsable_|delayType_|delayMaxTime_|pinType_|"
                  r"pinName_|name_|pinValueType_|lastCenter.|checked|bIs\w+|updateStates_|selectedNodes_|groups_|"
                  r"nodes_|connectors_|(tri|ref)(In|Out)Ports_)(\s|$)")


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    text = subprocess.run([sys.executable, str(Path(__file__).with_name("exml.py")), sys.argv[1], "."],
                          capture_output=True, text=True, encoding="utf-8", errors="replace").stdout
    wanted = re.compile(sys.argv[2], re.IGNORECASE) if len(sys.argv) > 2 else None
    names, lines, node = {}, defaultdict(list), None
    for line in text.splitlines():
        path, _, rest = line.partition("  ")
        parts = path.split("/")
        if len(parts) < 4 or parts[2] != "objects":
            continue
        if len(parts) == 4:
            found = re.search(r"objectIndex=(\d+)", rest)
            node = int(found[1])
            kind = re.search(r"(?<!original_)type=(\S+)", rest)[1].split(".")[-1]
            where = re.search(r"path=(\S*)", rest)[1]
            names[node] = f"{kind.removeprefix('Sequence')} {where.replace('entities_.', '').replace('nodes_.', '')}"
            continue
        inside = "/".join(parts[4:])
        target = re.search(r"objectIndex=(\d+)", rest)
        if target and "connections_/reference" in inside:
            pin = re.search(r"relativePath=(\S*)", rest)[1]
            lines[node].append((inside.split("/connections_")[0], int(target[1]), pin))
        elif target:
            lines[node].append((f"{inside} ->", int(target[1]), ""))
        elif not DULL.search("/" + inside):
            value = rest.strip().split("  ")[0]
            if value and not value.startswith("type=") and value not in ("0", "False", "-1"):
                lines[node].append(f"{inside} = {value}")
    for node, name in names.items():
        shown = [line if isinstance(line, str) else f"{line[0]} -> #{line[1]} {names.get(line[1], '?')} {line[2]}"
                 for line in lines[node]]
        if wanted and not any(map(wanted.search, [name, *shown])):
            continue
        print(f"#{node} {name}")
        for line in shown:
            print(f"      {line}")


if __name__ == "__main__":
    main()
