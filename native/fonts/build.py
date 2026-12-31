"""Build AOA Han from verified OFL releases. No Python needed by the client.

On a development host, run:
    python -m pip install fonttools==4.69.1 brotli==1.2.1
    python native/fonts/build.py
The first WOFF2 conversion may take a few minutes. Cache is in .cache/fontwork.
"""
import hashlib
import io
from pathlib import Path
import struct
import urllib.request
import zipfile
import zlib

from fontTools import subset
from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.transformPen import TransformPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont, newTable

HERE = Path(__file__).resolve().parent
CACHE = HERE.parents[1] / ".cache" / "fontwork"
CACHE.mkdir(parents=True, exist_ok=True)
FUSION = "https://api.github.com/repos/TakWolf/fusion-pixel-font/releases/assets/728962235"
NOTO = ("https://fonts.gstatic.com/l/font?kit=k3kCo84MPvpLmixcA63oeAL7Iqp5IZJF9bmaG9_FnYxVtvXvwU6Cd_zl4_II3"
        "EyzqOb3MtPSX_7whz1r0QWiU-qzCrL9UjjLP_o-ZoJkoYbgb1-dFVx7Vh7013-j7KgnND-vs7xmbWe5suIvjYIURNDbkXmSr"
        "QxgvLxoavUpdRajRlnS6Q18Lr_biBkBsxLYMAZ5sDPOfH7KLfHswBmhLRWSguRQ8I4pk5cO20KPg_nqkYgrEU-deidd5p0tl"
        "uCtcJnmpUxrYJ66atKT7D3533bmnQuPiLzb15ABAPulyB5Vu7OmKJHQlnsIGy7AVQBUd8lForOpYwkMjrlw4aUDxWs"
        "&skey=cf0bb10b5602fdc3&v=v41")
OFL = "https://raw.githubusercontent.com/google/fonts/main/ofl/notosanssc/OFL.txt"


def verified(name, url, sha):
    path = CACHE / name
    if not path.is_file():
        req = urllib.request.Request(url, headers={"Accept": "application/octet-stream"})
        with urllib.request.urlopen(req, timeout=180) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != sha:
            raise ValueError(f"Unexpected download for {name}")
        path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != sha:
        raise ValueError(f"Wrong SHA-256 for {path}")
    return path


def inputs():
    archive = verified("fusion.zip", FUSION, "5dec211c35db7d5aecfe7c482c672313fa122df98510261fea1894c82088d0b3")
    extra = verified("extra.font", NOTO, "92f0c3d632bbd001e8678db3b5791f9cca8858122e399d1842f14ccc6ba9f32e")
    license_path = verified("extra.license", OFL, "1c05c68c34f9708415aada51f17e1b0092d2cea709bf4a94cd38114f9e73d7d9")
    ttf = CACHE / "full.ttf"
    digest = "28a86a682b2f17d66dfe53391a8592c7ec1dd2367caf842291a93602de7a8ffa"
    with zipfile.ZipFile(archive) as z:
        notices = [(name, z.read(name)) for name in z.namelist() if name.endswith(".txt")]
        if not ttf.is_file() or hashlib.sha256(ttf.read_bytes()).hexdigest() != digest:
            source = z.read("fusion-pixel-12px-proportional-zh_hans.ttf.woff2")
            font = TTFont(io.BytesIO(source), recalcTimestamp=False)
            font.flavor = None
            font.save(ttf)
    notices.append(("Noto Sans SC / OFL.txt", license_path.read_bytes()))
    heading = (
        "AOA Han Regular\n\n"
        "This renamed and modified subset is distributed under the SIL Open Font License 1.1.\n"
        "It uses Fusion Pixel 12px proportional zh-Hans, release 2026.11.10.\n"
        "https://github.com/TakWolf/fusion-pixel-font/releases/tag/2026.11.10\n"
        "Missing GB2312 glyphs are taken from Noto Sans SC Regular, Google Fonts v41.\n"
        "https://github.com/google/fonts/tree/main/ofl/notosanssc\n"
        "The changes include subsetting, scaling the added outlines and updating font metadata.\n"
        "The following original notices and licenses apply to the font only.\n"
    )
    license_data = heading.encode() + b"".join(
        b"\n----- " + name.encode() + b" -----\n\n" + data + b"\n" for name, data in notices)
    (HERE / "OFL.txt").write_bytes(license_data)
    return TTFont(ttf, recalcTimestamp=False), TTFont(extra, recalcTimestamp=False)


def build():
    f, supplement = inputs()
    # Keep only BMP characters for a simple Microsoft Unicode format-4 cmap.
    gb = {ord(c) for a in range(0xA1, 0xF8) for b in range(0xA1, 0xFF)
          for c in bytes((a, b)).decode("gb2312", "ignore")}
    ui = {ord(c) for p in HERE.parent.iterdir() if p.suffix in {".c", ".rc", ".h"}
          for c in p.read_text(encoding="utf-8-sig") if ord(c) > 127}
    required = gb | ui | set(range(32, 127))
    wanted = required | {ord(c) for c in bytes(range(128, 256)).decode("cp1252", "ignore")}
    for a, b in [(0x2000, 0x2070), (0x2190, 0x2200), (0x2500, 0x2580),
                 (0x3000, 0x3040), (0xFF01, 0xFF66), (0xFFE0, 0xFFE7)]:
        wanted.update(range(a, b))
    wanted.update(map(ord, "✔✓✗☑★☆▲▶▼◀●○◆◇…"))
    for tag in ("GSUB", "GPOS", "vhea", "vmtx"):
        if tag in f:
            del f[tag]
    opts = subset.Options()
    opts.hinting = False
    opts.notdef_outline = True
    opts.recalc_timestamp = False
    sub = subset.Subsetter(options=opts)
    sub.populate(unicodes=sorted(wanted))
    sub.subset(f)
    missing = sorted(required - set(f.getBestCmap()))
    glyphs = supplement.getGlyphSet()
    src = supplement.getBestCmap()
    scale = f["head"].unitsPerEm / supplement["head"].unitsPerEm
    for cp in missing:
        key = f"uni{cp:04X}"
        if cp not in src:
            raise ValueError(f"Source font coverage missing U+{cp:04X}")
        pen = DecomposingRecordingPen(glyphs)
        glyphs[src[cp]].draw(pen)
        result = TTGlyphPen(None)
        pen.replay(TransformPen(result, (scale, 0, 0, scale, 0, 0)))
        g = result.glyph()
        g.recalcBounds(f["glyf"])
        f["glyf"][key] = g
        f["hmtx"].metrics[key] = (round(supplement["hmtx"][src[cp]][0] * scale), g.xMin)
        for table in f["cmap"].tables:
            if table.isUnicode():
                table.cmap[cp] = key
    f.setGlyphOrder(f["glyf"].glyphOrder)
    f["name"].names.clear()
    names = {
        0: "Copyright 2022 TakWolf. Additional glyphs copyright 2014-2021 Adobe. See OFL.txt.",
        1: "AOA Han", 2: "Regular", 3: "AOAHan-Regular-20261110-1",
        4: "AOA Han Regular", 5: "Version 1.00", 6: "AOAHan-Regular",
        10: "Modified Fusion Pixel and Noto Sans SC subset for desktop display",
        13: "Licensed under the SIL Open Font License, Version 1.1. See OFL.txt.",
        14: "https://openfontlicense.org/",
    }
    for identifier, value in names.items():
        f["name"].setName(value, identifier, 3, 1, 0x409)
    for identifier in (1, 2, 4, 6):
        f["name"].setName(names[identifier], identifier, 3, 1, 0x804)
    os2 = f["OS/2"]
    os2.ulCodePageRange1 = (1 << 18) | 1  # CP936 and CP1252
    os2.ulCodePageRange2 = 0
    os2.fsSelection = 64  # Regular
    os2.recalcUnicodeRanges(f)
    f["head"].flags &= ~(1 << 11)
    f["gasp"] = newTable("gasp")
    f["gasp"].gaspRange = {12: 0, 65535: 2}
    out = io.BytesIO()
    f.save(out)
    raw = out.getvalue()
    check = TTFont(io.BytesIO(raw), checkChecksums=2)
    cmap = check["cmap"].getcmap(3, 1)
    assert cmap.format == 4 and required <= cmap.cmap.keys()
    assert len(gb) == 7445 and check["name"].getDebugName(1) == "AOA Han"
    assert len(raw) < 8 * 1024 * 1024 and "glyf" in check
    compressor = zlib.compressobj(level=9, wbits=-15)
    data = struct.pack("<I", len(raw)) + compressor.compress(raw) + compressor.flush()
    assert zlib.decompress(data[4:], wbits=-15) == raw
    (HERE / "AOA-Han.deflate").write_bytes(data)
    print(f"GB2312 {len(gb)}, UI {len(ui)}, supplement {len(missing)}, total {len(cmap.cmap)}")
    print(f"TTF {len(raw)} bytes, packed {len(data)} bytes, SHA-256 {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    build()
