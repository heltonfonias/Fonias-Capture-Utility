"""Build the bundled UI font from NotoSansCJKsc-Regular.otf using fonttools."""

import argparse
from pathlib import Path

from fontTools import subset
from fontTools.ttLib import TTFont


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("original", type=Path, help="Noto Sans CJK SC Regular OpenType font")
    args = parser.parse_args()

    root = Path(__file__).resolve().parents[1]
    strings = (root / "src/translations.inc").read_text(encoding="utf-8")
    strings += (root / "src/localization.h").read_text(encoding="utf-8")
    codepoints = set(range(32, 127)) | {ord(char) for char in strings if char >= " "}
    codepoints.update(map(ord, " ×·—…0123456789"))

    family = "Fonias Interface SC"
    postscript_name = "FoniasInterfaceSC-Regular"
    font = TTFont(args.original, recalcTimestamp=False)
    options = subset.Options()
    options.name_IDs = ["*"]
    subsetter = subset.Subsetter(options=options)
    subsetter.populate(unicodes=codepoints)
    subsetter.subset(font)
    descriptions = {1: family, 2: "Regular", 3: postscript_name, 4: family, 6: postscript_name,
                    16: family, 17: "Regular", 21: family, 22: "Regular"}
    for name in font["name"].names:
        description = descriptions.get(name.nameID)
        if description is not None:
            name.string = description.encode(name.getEncoding())

    cff = font["CFF "].cff
    cff.fontNames[0] = postscript_name
    cff[0].FamilyName = family
    cff[0].FullName = family
    font.save(root / "assets/fonts/FoniasInterfaceSC.otf")


if __name__ == "__main__":
    main()
