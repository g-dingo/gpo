"""Rebuild both bundled WOFF2 fonts with fonttools[woff] from their upstream TTFs."""
import argparse
from pathlib import Path
import re

from fontTools import subset
from fontTools.ttLib import TTFont


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("symbols", help="SymbolsNerdFont-Regular.ttf from Nerd Fonts 3.4.0")
    parser.add_argument("color", help="NotoColorEmoji-Regular.ttf from Google Fonts (COLRv1)")
    args = parser.parse_args()
    web = Path(__file__).resolve().parents[1] / "web"
    css = (web / "style.css").read_text()
    points = {int(code, 16) for code in re.findall(r'\.tile\.nf-[\w-]+::before\{content:"\\([a-f0-9]+)"', css)}
    symbols = {code for code in points if 0xE000 <= code <= 0xF8FF}
    for path, family, codes, target in (
        (args.symbols, "GPO Icons", symbols, "icons.woff2"),
        (args.color, "GPO Color", points - symbols, "color.woff2"),
    ):
        font = TTFont(path, recalcTimestamp=False)
        if not codes or not codes.issubset(font.getBestCmap()):
            raise ValueError(f"Missing glyphs for {family}: {codes - font.getBestCmap().keys()}")
        if path == args.color and font["COLR"].version != 1:
            raise ValueError("Expected Noto Color Emoji with COLRv1")
        if "SVG " in font:
            del font["SVG "]
        selection = subset.Subsetter()
        selection.populate(unicodes=codes)
        selection.subset(font)
        for record in font["name"].names:
            if record.nameID in (1, 3, 4, 6):
                label = family.replace(" ", "") + "-Regular" if record.nameID == 6 else family
                record.string = label.encode(record.getEncoding())
        font.flavor = "woff2"
        font.save(web / target)
        print(f"{target}  {len(codes)} glyphs")


if __name__ == "__main__":
    main()
