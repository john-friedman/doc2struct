"""Generate Unicode recovery fingerprints from reference TrueType fonts.

Development only: requires fontTools. The output contains geometry hashes and
Unicode identifiers, not font programs or outlines. Runtime needs neither
fontTools nor installed fonts. Supply reference .ttf/.ttc paths explicitly.
"""
import argparse
import hashlib
import math
from pathlib import Path
from fontTools.ttLib import TTFont
from pdf_geometry import GeometryPen, glyph_texts, silhouette


def quantize(value):
    return int(math.floor(value + .5)) if value >= 0 else -int(math.floor(-value + .5))


def canonical(contours):
    result = []
    for contour in contours:
        points = [(quantize(x * 2048), quantize(y * 2048), int(on)) for x, y, on in contour]
        if len(points) > 1 and points[0] == points[-1]:
            points.pop()
        changed = True
        while changed and len(points) > 2:
            changed = False
            for i, b in enumerate(points):
                a, c = points[i - 1], points[(i + 1) % len(points)]
                midpoint = b[2] and not a[2] and not c[2] and 2*b[0] == a[0]+c[0] and 2*b[1] == a[1]+c[1]
                line = a[2] and b[2] and c[2] and (b[0]-a[0])*(c[1]-b[1]) == (b[1]-a[1])*(c[0]-b[0]) and (b[0]-a[0])*(c[0]-b[0])+(b[1]-a[1])*(c[1]-b[1]) >= 0
                if b == a or midpoint or line:
                    points.pop(i)
                    changed = True
                    break
        if points:
            result.append(min(tuple(points[i:] + points[:i]) for i in range(len(points))))
    return tuple(sorted(result))


def fingerprint(contours):
    a, b, mask = 14695981039346656037, 7809847782465536322, (1 << 64) - 1
    values = [len(contours)]
    for contour in contours:
        values.append(len(contour))
        for point in contour:
            values.extend(point)
    for value in values:
        for byte in (value & 0xffffffff).to_bytes(4, 'little'):
            a = ((a ^ byte) * 1099511628211) & mask
            b = ((b ^ (byte ^ 165)) * 1099511628211) & mask
    return a, b


def preferred(code):
    return code >= 0x80000000 or 32 <= code <= 0x24f or 0x2000 <= code <= 0x214f or 0x2190 <= code <= 0x22ff or 0x2500 <= code <= 0x27bf or 0xfb00 <= code <= 0xfb06


def text_code(text):
    if len(text) == 1:
        return ord(text)
    if len(text) <= 3 and text.isascii():
        return 0x80000000 | sum(ord(c) << (16-8*i) for i,c in enumerate(text))
    return 0


def choose_code(codes):
    candidates = sorted(cp for cp in codes if preferred(cp))
    strings = set()
    for cp in candidates:
        if cp >= 0x80000000:
            strings.add(''.join(chr((cp >> shift) & 255) for shift in [16,8,0] if (cp >> shift) & 255))
        elif cp < 128:
            strings.add(chr(cp))
        elif 0xfb00 <= cp <= 0xfb06:
            strings.add(['ff','fi','fl','ffi','ffl','st','st'][cp-0xfb00])
    if len(strings) > 1:
        return 0
    if strings:
        return text_code(next(iter(strings)))
    return candidates[0] if candidates else 0


def generate_identities(fonts, output):
    catalog, sources, geometry, geometry_styles = {}, [], {}, {}
    for path in fonts:
        tt = TTFont(path, fontNumber=0)
        if 'glyf' not in tt:
            continue
        sources.append((path.name, hashlib.sha256(path.read_bytes()).hexdigest()))
        glyphs = {}
        for cp, glyph in (tt.getBestCmap() or {}).items():
            if cp >= 32 and not 0xe000 <= cp <= 0xf8ff and cp < 0x10000:
                glyphs.setdefault(glyph, set()).add(cp)
        units = tt['head'].unitsPerEm
        glyph_set = tt.getGlyphSet()
        for glyph, texts in glyph_texts(tt).items():
            codes = {text_code(text) for text in texts} - {0}
            if not codes:
                continue
            glyphs.setdefault(glyph,set()).update(codes)
            pen = GeometryPen(glyph_set,1/units)
            glyph_set[glyph].draw(pen)
            signature = pen.signature()
            if signature and signature[0] <= 64:
                key = (signature[0],tuple(round(v,8) for v in signature[1]))
                geometry.setdefault(key,set()).update(codes)
                style = tt['head'].macStyle & 3
                geometry_styles[key] = geometry_styles.get(key,style) & style
        for glyph, codes in glyphs.items():
            g = tt['glyf'][glyph]
            if not g.numberOfContours or tt.getGlyphID(glyph) == 0:
                continue
            coordinates, ends, flags = g.getCoordinates(tt['glyf'])
            if not coordinates or len(coordinates) > 512 or len(ends) > 64:
                continue
            start, contours = 0, []
            for end in ends:
                contours.append([(x/units, y/units, flag & 1) for (x,y), flag in zip(coordinates[start:end+1],flags[start:end+1])])
                start = end + 1
            shape = canonical(contours)
            if shape:
                catalog.setdefault(fingerprint(shape), set()).update(codes)
    aliases, records = [], []
    for key, codes in sorted(catalog.items()):
        candidates = sorted(cp for cp in codes if preferred(cp))
        if not candidates:
            continue
        chosen = choose_code(codes)
        offset = len(aliases)
        aliases.extend(sorted(codes))
        records.append((*key, chosen, offset, len(codes)))
    lines = ['/* Generated by build_scripts/generate_pdf_fingerprints.py.',
             ' * Exact canonical geometry hashes and Unicode aliases; no outlines.',
             *[f' * {name}: {sha}' for name, sha in sources], ' */',
             'typedef struct { uint64_t a,b;uint32_t unicode,first;uint16_t count; } FontFingerprint;',
             'static const uint32_t font_fingerprint_aliases[] = {']
    lines.extend('    '+','.join(f'0x{cp:x}' for cp in aliases[i:i+16])+',' for i in range(0,len(aliases),16))
    lines.extend(['};', 'static const FontFingerprint font_fingerprints[] = {'])
    lines.extend(f'    {{UINT64_C(0x{a:016x}),UINT64_C(0x{b:016x}),0x{cp:x},{offset},{count}}},' for a,b,cp,offset,count in records)
    lines.append('};')
    output.write_text('\n'.join(lines)+'\n', encoding='utf-8')
    geometric = [(count,features,choose_code(codes)) for (count,features),codes in sorted(geometry.items()) if choose_code(codes)]
    geometric.sort(key=lambda item: (item[0], item[1][4], item[1]))
    offsets = [sum(count < i for count,features,code in geometric) for i in range(66)]
    lines = ['/* Generated geometric identities for format-converted outlines.',
             ' * Bounding boxes and signed-area moments; no glyph outlines. */',
             'typedef struct { float f[10];uint32_t unicode,flags; } FontGeometryRecord;',
             'static const unsigned font_geometry_offsets[] = {'+','.join(map(str,offsets))+'};',
             'static const FontGeometryRecord font_geometry_records[] = {']
    for count, features, code in geometric:
        values=[]
        for v in features:
            value=f'{v:.9g}'
            if '.' not in value and 'e' not in value:value+='.0'
            values.append(value+'f')
        lines.append('    {{'+','.join(values)+'},0x'+format(code,'x')+','+str(geometry_styles[(count,features)])+'},')
    lines.append('};')
    output.with_name('pdf_glyph_geometry.h').write_text('\n'.join(lines)+'\n',encoding='utf-8')
    print(f'{len(records)} fingerprints, {len(aliases)} aliases, {len(geometric)} geometric identities, {len(sources)} reference fonts')


def generate_shapes(fonts, output):
    shapes = {}
    sources = []
    for path in fonts:
        tt = TTFont(path, fontNumber=0)
        sources.append((path.name, hashlib.sha256(path.read_bytes()).hexdigest()))
        units = tt['head'].unitsPerEm
        glyph_set = tt.getGlyphSet()
        for glyph,texts in glyph_texts(tt).items():
            codes = {text_code(text) for text in texts} - {0}
            code = choose_code(codes)
            # Extended Latin lookalikes remain exact-match only. Unfamiliar
            # symbols require a much closer match in the runtime classifier.
            if not code or not (33 <= code <= 126 or code in (0xa3,0xa7,0xa9,0xae,0xb0,0xb7,0x20ac,0x2013,0x2014,0x2018,0x2019,0x201c,0x201d,0x2020,0x2021,0x2022,0x2026,0x2122) or 0x2190 <= code <= 0x22ff or 0x2500 <= code <= 0x27bf or code >= 0x80000000):
                continue
            pen = GeometryPen(glyph_set,1/units)
            glyph_set[glyph].draw(pen)
            signature = pen.signature()
            if not signature or signature[0]>64:
                continue
            count,features = signature
            bits = silhouette(pen,features[:4])
            if not bits:
                continue
            metrics = (features[2]-features[0],features[3]-features[1],features[1],features[3],tt['hmtx'][glyph][0]/units)
            key = (code,bits,tuple(round(v,8) for v in metrics),count)
            flags = tt['head'].macStyle & 3
            shapes[key] = shapes.get(key,flags) & flags
    lines = ['/* Generated text recovery silhouettes; 20 x 24 winding fill.',
             ' * Reference font notices: c/vendor/pdf_fonts/*.txt.',
             *[f' * {name}: {sha}' for name,sha in sources], ' */',
             'typedef struct { uint64_t bits[8];float metrics[5];uint32_t unicode;unsigned char contours,flags; } FontShapeRecord;',
             'static const FontShapeRecord font_shape_records[] = {']
    for (code,bits,metrics,count),flags in sorted(shapes.items()):
        words = ','.join(f'UINT64_C(0x{b:016x})' for b in bits)
        values = []
        for value in metrics:
            text = f'{value:.9g}'
            if '.' not in text and 'e' not in text:text += '.0'
            values.append(text+'f')
        lines.append('    {{'+words+'},{'+','.join(values)+'},0x'+format(code,'x')+f',{count},{flags}'+'},')
    lines.append('};')
    output.with_name('pdf_glyph_shapes.h').write_text('\n'.join(lines)+'\n',encoding='utf-8')
    print(f'{len(shapes)} approximate signatures from {len(sources)} open reference fonts')


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('fonts', nargs='*', type=Path)
    cli.add_argument('--output', type=Path, default=Path(__file__).resolve().parents[1] / 'c/src/pdf_glyph_fingerprints.h')
    cli.add_argument('--shape-fonts', nargs='+', type=Path, default=[],
                     help='Openly licensed fonts for approximate silhouettes')
    args = cli.parse_args()
    if not args.fonts and not args.shape_fonts:
        cli.error('supply reference fonts or --shape-fonts')
    if args.fonts:
        generate_identities(args.fonts,args.output)
    if args.shape_fonts:
        generate_shapes(args.shape_fonts,args.output)


if __name__ == '__main__':
    main()
