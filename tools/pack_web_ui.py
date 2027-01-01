#!/usr/bin/env python3
"""Fold the web interface into one page and gzip it for embed_web_ui.py.

One file means one request, which the miner answers fastest.
"""
import base64
import gzip
import shutil
import sys
from pathlib import Path


def fold(source: Path) -> bytes:
    """Put the style sheet, script and font inside index.html."""
    page = (source / "index.html").read_text(encoding="utf-8")
    style = (source / "app.css").read_text(encoding="utf-8")
    script = (source / "app.js").read_text(encoding="utf-8")
    font = base64.b64encode((source / "saira.woff2").read_bytes()).decode("ascii")
    parts = [
        (style, "url(saira.woff2)", f"url(data:font/woff2;base64,{font})"),
        (page, '<link rel="stylesheet" href="app.css">', None),
        (page, '<script src="app.js"></script>', None),
    ]
    for text, marker, _ in parts:
        if text.count(marker) != 1:
            raise ValueError(f"expected exactly one: {marker}")
    if "</script" in script or "</style" in style:
        raise ValueError("closing tag inside script or style")
    style = style.replace(parts[0][1], parts[0][2])
    page = page.replace(parts[1][1], f"<style>\n{style}</style>")
    page = page.replace(parts[2][1], f"<script>\n{script}</script>")
    return page.encode("utf-8")


def main() -> int:
    if len(sys.argv) != 3:
        print("Usage: pack_web_ui.py <source_dir> <output_dir>")
        return 1
    source, output = Path(sys.argv[1]), Path(sys.argv[2])
    try:
        page = fold(source)
    except (OSError, ValueError) as err:
        print(f"Web interface: {err}")
        return 1
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    # mtime=0 keeps the result identical from build to build
    packed = gzip.compress(page, compresslevel=9, mtime=0)
    (output / "index.html.gz").write_bytes(packed)
    print(f"  index.html: {len(page)} -> {len(packed)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
