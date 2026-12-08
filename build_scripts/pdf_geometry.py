"""Development-only glyph moment extraction for PDF recovery tables."""
import unicodedata
import math

from fontTools.pens.basePen import BasePen


class GeometryPen(BasePen):
    """Use the same curve sampling and polygon moments as the native reader."""

    def __init__(self, glyphs, scale=1):
        super().__init__(glyphs)
        self.scale = scale
        self.points = []
        self.polys = []
        self.p = (0, 0)
        self.moments = [0.0] * 6
        self.current_area = 0.0
        self.areas = []
        self.bounds = []

    def _integrate(self, x, y):
        nodes = (.033765242898424, .169395306766867, .380690406958402,
                 .619309593041598, .830604693233132, .966234757101576)
        weights = (.085662246189585, .180380786524069, .233956967286345,
                   .233956967286345, .180380786524069, .085662246189585)
        def point(t):
            return tuple(((c[3]*t+c[2])*t+c[1])*t+c[0] for c in (x, y))
        self.bounds.extend((point(0), point(1)))
        for t, weight in zip(nodes, weights):
            a, b = point(t)
            dx, dy = ((3*c[3]*t+2*c[2])*t+c[1] for c in (x, y))
            cross = (a*dy-b*dx)*weight
            values = (cross/2, a*cross/3, b*cross/3,
                      a*a*cross/4, b*b*cross/4, a*b*cross/4)
            self.current_area += values[0]
            for i, value in enumerate(values):
                self.moments[i] += value
        for c in (x, y):
            a, b, d = 3*c[3], 2*c[2], c[1]
            roots = []
            if a == 0:
                if b != 0:
                    roots.append(-d/b)
            elif (discriminant := b*b-4*a*d) >= 0:
                q = math.sqrt(discriminant)
                roots.extend(((-b-q)/(2*a), (-b+q)/(2*a)))
            self.bounds.extend(point(t) for t in roots if 0 < t < 1)

    def _moveTo(self, p):
        if self.points:
            self._closePath()
        self.p = p
        self.points = [(p[0] * self.scale, p[1] * self.scale)]

    def _lineTo(self, p):
        a, b = self.p
        self._integrate((a*self.scale, (p[0]-a)*self.scale, 0, 0),
                        (b*self.scale, (p[1]-b)*self.scale, 0, 0))
        self.p = p
        self.points.append((p[0] * self.scale, p[1] * self.scale))

    def _qCurveToOne(self, q, end):
        p = self.p
        self._integrate(*[tuple(v*self.scale for v in (p[i], 2*(q[i]-p[i]), p[i]-2*q[i]+end[i], 0))
                          for i in (0, 1)])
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
        self._integrate(*[tuple(v*self.scale for v in (p[i], 3*(a[i]-p[i]), 3*(p[i]-2*a[i]+b[i]), -p[i]+3*a[i]-3*b[i]+end[i]))
                          for i in (0, 1)])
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
            a, b = self.points[-1]
            x, y = self.points[0]
            self._integrate((a, x-a, 0, 0), (b, y-b, 0, 0))
            self.areas.append(self.current_area)
            self.current_area = 0.0
            self.polys.append(self.points)
        self.points = []

    def _endPath(self):
        self._closePath()

    def signature(self):
        if self.points:
            self._closePath()
        area, mx, my, mxx, myy, mxy = self.moments
        contours = sum(abs(value) > 5e-10 for value in self.areas)
        if not contours or abs(area) < 1e-9 or not self.bounds:
            return None
        return contours, [
            min(x for x, y in self.bounds), min(y for x, y in self.bounds),
            max(x for x, y in self.bounds), max(y for x, y in self.bounds),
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
