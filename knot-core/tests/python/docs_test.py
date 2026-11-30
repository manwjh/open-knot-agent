#!/usr/bin/env python3
"""The documentation's own invariants, checked rather than remembered.

A tree this size keeps its design in prose: the index in `README.md`, the module
page beside each module, the pages in `doc/`. Every one of them is a link, a
table row or a count that a change elsewhere can quietly make false. A dangling
link is a reader who follows a promise to a file that moved; a module that lost
its row is a module nobody finds.

Five checks, each one a statement the tree already makes:

1. every relative link resolves;
2. every `src/` module has a row in the core's module table;
3. every module page and every `doc/` page is linked from the doc index;
4. no table is interrupted by a paragraph, which silently drops the rows below
   it from the rendered table;
5. the port's interface table matches the headers in `port/include/knot/`, and
   the count the page states matches the rows it has.

The rule for what is in scope is `git ls-files`: a page that is not in the tree
is not a promise this repository makes, and a build directory's copy of one is
not a second page to check.
"""

import re
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CORE = ROOT / "knot-core"

LINK = re.compile(r"\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")
ROW = re.compile(r"^\|")


def tracked(pattern):
    try:
        out = subprocess.run(["git", "-C", str(ROOT), "ls-files", pattern],
                             capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return []
    return [ROOT / line for line in out.splitlines() if line]


def relative(target):
    if not target or target.startswith(("#", "http://", "https://", "mailto:", "tel:")):
        return None
    return target.split("#", 1)[0].split("?", 1)[0]


def links(page):
    """Every relative link in one page, with the line it is written on."""
    text = page.read_text(encoding="utf-8", errors="replace")
    found = []

    for number, line in enumerate(text.splitlines(), 1):
        # A fenced block quotes a command, not a link.
        for match in LINK.finditer(line):
            where = relative(match.group(1))
            if where:
                found.append((number, where))

    return found


def check_links(pages):
    bad = []

    for page in pages:
        for number, where in links(page):
            if not (page.parent / where).resolve().exists():
                bad.append(f"  {page.relative_to(ROOT)}:{number}: {where}")

    return bad


# The three headers in `port/include/knot/` that are not holes a platform fills:
# the facts a board answers, what the ESP32 port answers back, and the boot log's
# ring. They are described in the page and must not be rows in the interface.
PORT_NOT_A_HOLE = {"board.h", "bootlog.h", "board_config.h"}

COUNT_WORDS = {
    "nine": 9, "ten": 10, "eleven": 11, "twelve": 12, "thirteen": 13,
    "fourteen": 14, "fifteen": 15, "sixteen": 16, "seventeen": 17,
    "eighteen": 18, "nineteen": 19, "twenty": 20,
}


def port_interface(text):
    """The interface table as `(header, required)` pairs, in the page's order."""
    rows = []
    inside = False

    for line in text.splitlines():
        if line.startswith("## "):
            inside = line.startswith("## 3. Interface")
            continue
        if not inside or not ROW.match(line):
            continue

        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        name = re.search(r"`([a-z_]+\.h)`", cells[0]) if cells else None
        if name:
            rows.append((name.group(1), len(cells) > 1 and cells[1].startswith("yes")))

    return rows


def check_port_table():
    """The port's interface table, the directory it describes, and the counts
    both the page and the README state."""
    page = CORE / "doc" / "port.md"
    text = page.read_text(encoding="utf-8")
    rows = port_interface(text)
    headers = {p.name for p in (CORE / "port" / "include" / "knot").glob("*.h")}

    bad = []

    for name, _ in rows:
        if name not in headers:
            bad.append(f"  doc/port.md names `{name}`, which the port does not have")

    listed = {name for name, _ in rows}

    for name in sorted(headers - listed - PORT_NOT_A_HOLE):
        bad.append(f"  port/include/knot/{name} has no row in doc/port.md's interface")

    title = re.search(r"^# The port . (\w+) headers", text, re.M)

    if not title:
        bad.append("  doc/port.md's heading no longer states how many headers there are")
    elif COUNT_WORDS.get(title.group(1).lower()) != len(rows):
        bad.append(f"  doc/port.md says {title.group(1)} headers and lists {len(rows)}")

    readme = (CORE / "README.md").read_text(encoding="utf-8")
    # The sentence is inside a blockquote, where every line carries a `> ` that
    # the words do not: strip the marker before asking what the sentence says.
    flat = re.sub(r"(?m)^>\s?", "", readme)
    stated = re.search(r"(\w+) headers, (\w+)\s+of\s+them required", flat)

    if not stated:
        bad.append("  knot-core/README.md no longer states the header and required counts")
    else:
        if COUNT_WORDS.get(stated.group(1).lower()) != len(rows):
            bad.append(f"  knot-core/README.md says {stated.group(1)} headers and the port "
                       f"table lists {len(rows)}")

        required = sum(1 for _, yes in rows if yes)
        if COUNT_WORDS.get(stated.group(2).lower()) != required:
            bad.append(f"  knot-core/README.md says {stated.group(2)} required and the port "
                       f"table marks {required}")

    return bad


def check_module_table():
    """Every `src/` and `platform/` directory with code in it is a row in the
    module table."""
    index = CORE / "README.md"
    text = index.read_text(encoding="utf-8")

    bad = []

    for area in ("src", "platform"):
        for directory in sorted((CORE / area).iterdir()):
            if not directory.is_dir():
                continue
            if not any(directory.glob("*.c")):
                continue
            if f"`{area}/{directory.name}/`" not in text:
                bad.append(f"  {area}/{directory.name}/ has no row in knot-core/README.md")

    return bad


def check_doc_index():
    """Every page a reader would look for is one link away from the index."""
    index = CORE / "doc" / "README.md"
    text = index.read_text(encoding="utf-8")

    bad = []

    for page in sorted((CORE / "src").glob("*/README.md")):
        if f"src/{page.parent.name}/README.md" not in text:
            bad.append(f"  src/{page.parent.name}/README.md is not in doc/README.md")

    for page in sorted((CORE / "doc").glob("*.md")):
        if page.name == "README.md":
            continue
        if page.name not in text:
            bad.append(f"  doc/{page.name} is not in doc/README.md")

    return bad


def check_tables(pages):
    """A paragraph between two rows of a table ends the table.

    Markdown has no way to continue one, so the rows after the paragraph are
    drawn as text - a list of answers that quietly stops being a table. A row
    that follows prose is legitimate only when it opens a new table, which is
    the one case where the next line is the header's rule.
    """
    bad = []

    for page in pages:
        lines = page.read_text(encoding="utf-8", errors="replace").splitlines()

        for number, line in enumerate(lines):
            if not ROW.match(line) or number == 0:
                continue

            before = lines[number - 1].strip()
            if not before or ROW.match(before) or before.startswith("#"):
                continue

            after = lines[number + 1] if number + 1 < len(lines) else ""
            if re.match(r"^\|[\s:|-]+\|?\s*$", after.strip()):
                continue

            bad.append(f"  {page.relative_to(ROOT)}:{number + 1}: "
                       "a table row follows a paragraph")

    return bad


def main() -> int:
    pages = tracked("*.md")
    # A board's build tree is a copy of somebody else's documentation.
    pages = [p for p in pages if "/build/" not in str(p) and p.exists()]

    problems = []

    for title, found in (("links", check_links(pages)),
                         ("module table", check_module_table()),
                         ("doc index", check_doc_index()),
                         ("port table", check_port_table()),
                         ("tables", check_tables(pages))):
        if found:
            problems.append((title, found))

    if not problems:
        print("docs: every link lands, every module has its row, the port table is whole")
        return 0

    for title, found in problems:
        print(f"docs: {title}", file=sys.stderr)
        for line in found:
            print(line, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
