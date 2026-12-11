#!/usr/bin/env python3
"""
Combine the per-architecture Sparkle appcasts into the single feed the bundle points at.

generate_appcast refuses a directory holding both DMGs: it deduplicates on CFBundleVersion alone and
ignores the architecture, so it reports "Duplicate updates are not supported" instead of emitting two
items. Each CI job therefore signs the appcast for its own DMG, and this script merges those
per-architecture appcasts into one feed.

The arm64 item is placed first. Sparkle writes no sparkle:hardwareRequirements for an Intel build,
which makes that item match every machine including Apple Silicon, and Sparkle breaks a tie between
equal versions by taking the first match. Intel machines filter the arm64 item out on their own, so
the order only matters there.
"""

import argparse
import re
import sys

# The feed declares the Sparkle namespace once, here, so the merged items keep their prefixed
# attributes without each one having to carry the declaration.
HEADER = """<?xml version="1.0" standalone="yes"?>
<rss xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle" version="2.0">
    <channel>
        <title>{title}</title>
"""

FOOTER = """    </channel>
</rss>
"""

ITEM_PATTERN = re.compile(r"<item>.*?</item>", re.DOTALL)

# generate_appcast takes the channel title from the DMG's installer bundle, which names the
# installer rather than the application.
DEFAULT_TITLE = "Lumax"


def item_from(path: str) -> str:
    """
    Read one appcast and return its single item, indented for the merged document.

    @param path Path of an appcast produced by generate_appcast for one architecture.
    @return The item element as text.
    """
    try:
        with open(path, encoding="utf-8") as handle:
            text = handle.read()
    except FileNotFoundError:
        raise SystemExit(f"{path}: no such appcast")

    match = ITEM_PATTERN.search(text)
    if match is None:
        raise SystemExit(f"{path}: no <item> element found")

    # generate_appcast indents the item under a channel of its own. Strip that indentation and apply
    # one consistent layout instead, so the merged document is not a patchwork of two files.
    lines = [line.strip() for line in match.group(0).splitlines() if line.strip()]
    indented = []
    for index, line in enumerate(lines):
        # Only the opening and closing tags sit at the item's own level; everything between them is
        # a child of the item.
        indent = "        " if index == 0 or line == "</item>" else "            "
        indented.append(indent + line)

    return "\n".join(indented)


def main() -> int:
    """
    Merge the appcasts named on the command line into one feed.

    @return Zero on success.
    """
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--title", default=DEFAULT_TITLE, help="Channel title to write")
    parser.add_argument("-o", "--output", default="-", help="Feed to write, or - for stdout")
    parser.add_argument("appcasts", nargs="+", help="Per-architecture appcasts, arm64 first")
    args = parser.parse_args()

    parts = [item_from(path) for path in args.appcasts]

    body = HEADER.format(title=args.title)
    for part in parts:
        body += part + "\n"
    body += FOOTER

    if args.output == "-":
        sys.stdout.write(body)
    else:
        with open(args.output, "w", encoding="utf-8") as output:
            output.write(body)

    print(f"merged {len(parts)} item(s) into one appcast", file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())