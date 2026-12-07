"""Development-only glyph moment extraction for PDF recovery tables."""
import unicodedata

from fontTools.pens.basePen import BasePen


class GeometryPen(BasePen):
    """Use the same curve sampling and polygon moments as the native reader."""

    def __init__(self, glyphs, scale=1):
        super().__init__(glyphs)
        self.scale = scale
        self.points = []
        self.polys = []
        self.p = (0, 0)

    def _moveTo(self, p):
        if self.points:
            self.polys.append(self.points)
        self.p = p
        self.points = [(p[0] * self.scale, p[1] * self.scale)]

    def _lineTo(self, p):
        self.p = p
        self.points.append((p[0] * self.scale, p[1] * self.scale))

    def _qCurveToOne(self, q, end):
        p = self.p
        for i in range(1, 17):
            t = i / 16
            s = 1 - t
            self.points.append((
                (s*s*p[0] + 2*s*t*q[0] + t*t*end[0]) * self.scale,
                (s*s*p[1] + 2*s*t*q[1] + t*t*end[1]) * self.scale,
            ))
        self.p = end

    def _curveToOne(self, a, b, end):
        p = self.p
        for i in range(1, 17):
            t = i / 16
            s = 1 - t
            self.points.append((
                (s*s*s*p[0] + 3*s*s*t*a[0] + 3*s*t*t*b[0] + t*t*t*end[0]) * self.scale,
                (s*s*s*p[1] + 3*s*s*t*a[1] + 3*s*t*t*b[1] + t*t*t*end[1]) * self.scale,
            ))
        self.p = end

    def _closePath(self):
        if self.points:
            self.polys.append(self.points)
        self.points = []

    def _endPath(self):
        self._closePath()

    def signature(self):
        if self.points:
            self._closePath()
        area = mx = my = mxx = myy = mxy = 0
        points = []
        contours = 0
        for poly in self.polys:
            edges = list(zip(poly, poly[1:] + poly[:1]))
            total = sum(a[0]*b[1] - b[0]*a[1] for a, b in edges)
            if abs(total) < 1e-9:
                continue
            contours += 1
            points += poly
            for (x, y), (u, v) in edges:
                c = x*v - u*y
                area += c / 2
                mx += (x+u)*c / 6
                my += (y+v)*c / 6
                mxx += (x*x+x*u+u*u)*c / 12
                myy += (y*y+y*v+v*v)*c / 12
                mxy += (2*x*y+x*v+u*y+2*u*v)*c / 24
        if abs(area) < 1e-9:
            return None
        return contours, [
            min(x for x, y in points), min(y for x, y in points),
            max(x for x, y in points), max(y for x, y in points),
            abs(area), mx/area, my/area, mxx/area, myy/area, mxy/area,
        ]


def glyph_texts(tt):
    """Label ordinary glyphs and ligatures declared by the reference font."""
    result = {}
    for cp, glyph in (tt.getBestCmap() or {}).items():
        if (32 <= cp <= 0x24f or 0x2000 <= cp <= 0x214f or 0x2190 <= cp <= 0x22ff
                or 0x2500 <= cp <= 0x27bf or 0xfb00 <= cp <= 0xfb06):
            text = unicodedata.normalize('NFKC', chr(cp)) if 0xfb00 <= cp <= 0xfb06 else chr(cp)
            result.setdefault(glyph, set()).add(text)
    if 'GSUB' in tt:
        for _ in range(3):
            for lookup in tt['GSUB'].table.LookupList.Lookup:
                for sub in lookup.SubTable:
                    sub = getattr(sub, 'ExtSubTable', sub)
                    for first, ligatures in getattr(sub, 'ligatures', {}).items():
                        for ligature in ligatures:
                            parts = [result.get(g, set()) for g in [first] + ligature.Component]
                            if all(len(p) == 1 for p in parts):
                                text = ''.join(next(iter(p)) for p in parts)
                                if 1 < len(text) <= 3 and all('A' <= c <= 'Z' or 'a' <= c <= 'z' for c in text):
                                    result.setdefault(ligature.LigGlyph, set()).add(text)
    return result


def silhouette(pen, box):
    """The native reader's 20 by 24 nonzero-winding signature."""
    left, bottom, right, top = box
    width, height = right-left, top-bottom
    if width <= 1e-6 or height <= 1e-6:
        return None
    bits = [0]*8
    edges = [(a, b) for poly in pen.polys for a, b in zip(poly, poly[1:]+poly[:1])]
    for row in range(24):
        y = bottom+(row+.5)*height/24
        crossings = [(a[0]+(y-a[1])*(b[0]-a[0])/(b[1]-a[1]), 1 if b[1]>a[1] else -1)
                     for a,b in edges if a[1]<=y<b[1] or b[1]<=y<a[1]]
        for col in range(20):
            x = left+(col+.5)*width/20
            if sum(sign for cross,sign in crossings if cross>x):
                bit = row*20+col
                bits[bit//64] |= 1 << (bit%64)
    return tuple(bits)
