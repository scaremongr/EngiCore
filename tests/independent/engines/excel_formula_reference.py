"""Random spreadsheet formulas with expected values from hand-written reference functions.

The functions below follow the descriptions at support.microsoft.com and share no code with the engine.
    python excel_formula_reference.py [seed] [count] > excel_formula_cases.json
    python excel_formula_reference.py --second-opinion excel_formula_cases.json   (compares with the `formulas` package)
Expected "?" marks text whose meaning depends on regional settings: the engine must refuse it.
"""
import json, math, random, re, sys
from decimal import Decimal, ROUND_CEILING, ROUND_DOWN, ROUND_FLOOR, ROUND_HALF_UP, ROUND_UP


class XlError(Exception):
    pass


class Locale(Exception):
    pass


class Ref(list):
    """Rows of cell values."""


def digits15(x):
    return "%.14e" % x


def dec(x):
    return Decimal(digits15(x))


def number(v):
    if isinstance(v, XlError):
        raise v
    if v is None:
        return 0.0
    if isinstance(v, bool):
        return 1.0 if v else 0.0
    if isinstance(v, str):
        t = v.strip()
        m = re.fullmatch(r"([+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?)\s*(%?)", t)
        if m:
            return float(m.group(1)) / (100.0 if m.group(2) else 1.0)
        if re.fullmatch(r"[-+\d .,:/]*\d[-+\d .,:/]*", t):
            raise Locale(t)
        raise XlError("#VALUE!")
    return float(v)


def logical(v):
    if isinstance(v, XlError):
        raise v
    if isinstance(v, str):
        if v.upper() in ("TRUE", "FALSE"):
            return v.upper() == "TRUE"
        raise XlError("#VALUE!")
    return bool(v)


def text(v):
    if isinstance(v, XlError):
        raise v
    if v is None:
        return ""
    if isinstance(v, bool):
        return "TRUE" if v else "FALSE"
    if isinstance(v, str):
        return v
    s = "%.15g" % v
    if "e" in s:
        raise Locale(s)  # not tested here: how & writes very small numbers
    return s


def finite(x):
    if isinstance(x, complex) or math.isnan(x) or math.isinf(x):
        raise XlError("#NUM!")
    return x


def cells(r):
    return [v for row in r for v in row]


def rank(v):
    return 0 if isinstance(v, float) else 1 if isinstance(v, str) else 2


def order(a, b):
    if a is None:
        a = "" if isinstance(b, str) else False if isinstance(b, bool) else 0.0
    if b is None:
        b = "" if isinstance(a, str) else False if isinstance(a, bool) else 0.0
    if rank(a) != rank(b):
        return -1 if rank(a) < rank(b) else 1
    if isinstance(a, float):
        if digits15(a) == digits15(b):
            return 0
    elif isinstance(a, str):
        a, b = a.lower(), b.lower()
    return (a > b) - (a < b)


def compare(op, a, b):
    for v in (a, b):
        if isinstance(v, XlError):
            raise v
    c = order(a, b)
    return {"=": c == 0, "<>": c != 0, "<": c < 0, "<=": c <= 0, ">": c > 0, ">=": c >= 0}[op]


def aggregate_values(args, count=False):
    """Numbers of SUM and its relatives: in references only numbers, as arguments also text and logicals."""
    out = []
    for a in args:
        if isinstance(a, Ref):
            for v in cells(a):
                if isinstance(v, XlError) and not count:
                    raise v
                if isinstance(v, float):
                    out.append(v)
        else:
            try:
                out.append(number(a))
            except XlError:
                if not count:
                    raise
    return out


def wildcard(pattern):
    if not re.search(r"[*?]", pattern):
        return re.compile(re.escape(pattern), re.I | re.S)
    out, i = "", 0
    while i < len(pattern):
        ch = pattern[i]
        if ch == "~" and i + 1 < len(pattern):
            i += 1
            out += re.escape(pattern[i])
        else:
            out += ".*" if ch == "*" else "." if ch == "?" else re.escape(ch)
        i += 1
    return re.compile(out, re.I | re.S)


def criterion(c):
    """Condition of COUNTIF as a function of a cell value."""
    if c is None:
        c = 0.0
    if isinstance(c, XlError):
        return lambda v: isinstance(v, XlError) and str(v) == str(c)
    if isinstance(c, bool):
        return lambda v: isinstance(v, bool) and v == c
    if isinstance(c, float):
        op, rhs = "=", repr(c)
    else:
        op, rhs = re.match(r"(<>|<=|>=|<|>|=)?(.*)", c, re.S).groups()
        op = op or "="
    if op in ("=", "<>") and rhs in ("TRUE", "FALSE"):
        return lambda v: (isinstance(v, bool) and v == (rhs == "TRUE")) == (op == "=")
    if op in ("=", "<>") and rhs in ("#N/A", "#DIV/0!"):
        return lambda v: (isinstance(v, XlError) and str(v) == rhs) == (op == "=")
    if rhs == "" and op in ("=", "<>"):
        if op == "=":
            return lambda v: v is None or v == ""
        return lambda v: v is not None
    try:
        n = number(rhs)
    except XlError:
        n = None

    def numeric(v):
        if isinstance(v, bool) or v is None or isinstance(v, XlError):
            return None
        if isinstance(v, float):
            return v
        if op in ("=", "<>") and re.fullmatch(r"[+-]?\d+(\.\d+)?", v):
            return float(v)
        return None

    if n is not None:
        def test(v):
            x = numeric(v)
            if x is None:
                return op == "<>"
            return compare(op, x, n)
        return test
    pat = wildcard(rhs)

    def test_text(v):
        if not isinstance(v, str):
            return op == "<>"
        if op == "=":
            return bool(pat.fullmatch(v))
        if op == "<>":
            return not pat.fullmatch(v)
        return compare(op, v, rhs)
    return test_text


def pick(rng, crit):
    test = criterion(crit)
    return [test(v) for v in cells(rng)]


def conditional(kind, values, pairs):
    size = (len(pairs[0][0]), len(pairs[0][0][0]))
    for r, _ in pairs:
        if (len(r), len(r[0])) != size:
            raise XlError("#VALUE!")
    hit = [all(t) for t in zip(*[pick(r, c) for r, c in pairs])]
    if kind == "count":
        return float(sum(hit))
    if (len(values), len(values[0])) != size:
        raise XlError("#VALUE!")
    got = []
    for h, v in zip(hit, cells(values)):
        if h and isinstance(v, XlError):
            raise v
        if h and isinstance(v, float):
            got.append(v)
    if kind == "sum":
        return sum(got, 0.0)
    if not got:
        raise XlError("#DIV/0!")
    return sum(got) / len(got)


def find(line, key, wild=False):
    for i, v in enumerate(line):
        if v is None or isinstance(v, XlError) or rank(v) != rank(key):
            continue
        if isinstance(key, str) and wild:
            if wildcard(key).fullmatch(v):
                return i
        elif isinstance(key, str):
            if v.lower() == key.lower():
                return i
        elif v == key:
            return i
    return None


def find_sorted(line, key):
    at = None
    for i, v in enumerate(line):
        if v is None or isinstance(v, XlError) or rank(v) != rank(key):
            continue
        if order(v, key) <= 0:
            at = i
    return at


def rounded(x, d, mode):
    d = int(d)
    q = Decimal(1).scaleb(-d)
    return float((dec(x) / q).to_integral_value(rounding=mode) * q)


# ---- Random formulas: every generator returns (formula text, function without arguments giving the value) ----

R = random.Random()
ROWS, COLS = 12, 8
GRID = {}


def name(r, c):
    return "ABCDEFGH"[c] + str(r + 1)


def make_grid():
    """A numbers, B sorted numbers, C texts, D mixed, E sorted texts, F money, G blanks and errors, H logicals."""
    GRID.clear()
    words = ["Кабель", "кабель ВВГ", "Труба", "Лоток", "труба 20", "Б-1", "a*b", "a~b", ""]
    sorted_numbers = sorted(R.sample(range(-20, 60), ROWS))
    sorted_words = sorted(R.sample(["альфа", "бета", "вега", "гамма", "дельта", "жук", "зеро", "код", "лес", "мост", "нить", "опора", "пост"], ROWS))
    for r in range(ROWS):
        GRID[r, 0] = float(R.choice([R.randint(-9, 9), round(R.uniform(-50, 50), 2), R.randint(1, 5)]))
        GRID[r, 1] = float(sorted_numbers[r])
        GRID[r, 2] = R.choice(words)
        GRID[r, 3] = R.choice([None, float(R.randint(0, 5)), "3", "2.5", "x", "", True, False, float(R.randint(0, 5)), XlError("#N/A") if R.random() < 0.3 else None])
        GRID[r, 4] = sorted_words[r]
        GRID[r, 5] = round(R.uniform(0, 100000), 2)
        GRID[r, 6] = R.choice([None, None, float(R.randint(0, 3)), XlError("#DIV/0!") if R.random() < 0.2 else None])
        GRID[r, 7] = R.random() < 0.5


def value_at(r, c):
    return GRID.get((r, c))


def cell_ref(col=None):
    r, c = R.randrange(ROWS), R.randrange(COLS) if col is None else col
    return name(r, c), lambda: value_at(r, c)


def rng(c1=None, c2=None, r1=None, r2=None):
    if c1 is None:
        c1 = R.randrange(COLS)
        c2 = min(COLS - 1, c1 + R.choice([0, 0, 0, 1, 2]))
    if c2 is None:
        c2 = c1
    if r1 is None:
        r1, r2 = sorted(R.sample(range(ROWS), 2))
    ref = Ref([[value_at(r, c) for c in range(c1, c2 + 1)] for r in range(r1, r2 + 1)])
    return "%s:%s" % (name(r1, c1), name(r2, c2)), lambda: ref


def number_literal():
    x = R.choice([R.randint(0, 9), round(R.uniform(0, 100), R.choice([1, 2, 3])), R.randint(1, 5)])
    return str(x), lambda: float(x)


def quoted(s):
    return '"%s"' % s.replace('"', '""'), lambda: s


def num(depth):
    if depth <= 0:
        return R.choice([number_literal, lambda: cell_ref(0), lambda: cell_ref(5), lambda: cell_ref(1)])()
    kind = R.choice(NUMERIC)
    return kind(depth - 1)


def g_binary(d):
    (fa, a), (fb, b), op = num(d), num(d), R.choice("+-*/")

    def run():
        x, y = number(a()), number(b())
        if op == "/" and y == 0:
            raise XlError("#DIV/0!")
        z = {"+": lambda: x + y, "-": lambda: x - y, "*": lambda: x * y, "/": lambda: x / y}[op]()
        return 0.0 if op in "+-" and abs(z) < 1e-15 * max(abs(x), abs(y)) else z
    return "(%s%s%s)" % (fa, op, fb), run


def g_chain(d):
    """Precedence and associativity without parentheses."""
    parts = [R.randint(1, 4) for _ in range(4)]
    ops = [R.choice(["+", "-", "*", "/", "^"]) for _ in range(3)]
    signs = [R.choice(["", "", "-"]) for _ in range(4)]
    pct = [R.choice(["", "", "", "%"]) for _ in range(4)]

    def run():
        vals = [(-float(p) if s else float(p)) / (100.0 if q else 1.0) for p, s, q in zip(parts, signs, pct)]
        todo = list(ops)
        for level in ("^", "*/", "+-"):
            i = 0
            while i < len(todo):
                if todo[i] in level:
                    x, y = vals[i], vals[i + 1]
                    if todo[i] == "^":
                        if x < 0 and y != int(y):
                            root = abs(1 / y)
                            if abs(root - round(root)) < 1e-9 and round(root) % 2 == 1:
                                raise Locale("odd root")
                            raise XlError("#NUM!")
                        z = finite(x ** y)
                    else:
                        z = {"*": x * y, "/": x / y if y else None, "+": x + y, "-": x - y}[todo[i]]
                    vals[i:i + 2] = [z]
                    del todo[i]
                else:
                    i += 1
        return vals[0]
    return "(%s)" % "".join(s + str(p) + q + o for s, p, q, o in zip(signs, parts, pct, ops + [""])), run


def value_or_error(run):
    try:
        return run()
    except XlError as e:
        return e


def g_aggregate(d):
    fn = R.choice(["SUM", "AVERAGE", "COUNT", "COUNTA", "MAX", "MIN", "PRODUCT"])
    args = [R.choice([lambda: rng(), lambda: rng(), lambda: num(d), lambda: cell_ref(), lambda: quoted(R.choice(["5", "x", "2.5"]))])() for _ in range(R.randint(1, 3))]

    def run():
        vals = [value_or_error(a[1]) for a in args]
        wrapped = []
        for (f, _), v in zip(args, vals):
            wrapped.append(Ref([[v]]) if not isinstance(v, Ref) and re.fullmatch(r"[A-H]\d+|INDEX\(.*\)", f) else v)
        if fn == "COUNTA":
            n = 0
            for v in wrapped:
                n += sum(x is not None for x in cells(v)) if isinstance(v, Ref) else 1
            return float(n)
        nums = aggregate_values(wrapped, fn == "COUNT")
        if fn == "COUNT":
            return float(len(nums))
        if fn == "AVERAGE" and not nums:
            raise XlError("#DIV/0!")
        return {"SUM": lambda: sum(nums, 0.0), "AVERAGE": lambda: sum(nums) / len(nums), "MAX": lambda: max(nums or [0.0]),
                "MIN": lambda: min(nums or [0.0]), "PRODUCT": lambda: math.prod(nums) if nums else 0.0}[fn]()
    return "%s(%s)" % (fn, ",".join(a[0] for a in args)), run


def g_round(d):
    fn = R.choice(["ROUND", "ROUNDUP", "ROUNDDOWN", "TRUNC"])
    (fa, a), k = num(d), R.randint(-2, 4)
    mode = {"ROUND": ROUND_HALF_UP, "ROUNDUP": ROUND_UP}.get(fn, ROUND_DOWN)
    return "%s(%s,%d)" % (fn, fa, k), lambda: rounded(number(a()), k, mode)


def g_multiple(d):
    fn = R.choice(["CEILING", "FLOOR", "MROUND", "_xlfn.CEILING.MATH", "_xlfn.FLOOR.MATH"])
    (fa, a), s = num(d), R.choice([1, 2, 5, 0.5, 0.25, 10, -2, 0])
    mode_arg = R.choice([None, 0, 1]) if fn.endswith("MATH") else None

    def run():
        x, step = number(a()), float(s)
        up = fn == "CEILING" or fn == "_xlfn.CEILING.MATH"
        if fn == "MROUND":
            if x == 0 or step == 0:
                return 0.0
            if (x > 0) != (step > 0):
                raise XlError("#NUM!")
            return float(dec(x / step).to_integral_value(rounding=ROUND_HALF_UP)) * step
        if x == 0:
            return 0.0
        if fn.endswith("MATH"):
            step = abs(step)
            if step == 0:
                return 0.0
            if mode_arg and x < 0:
                up = not up
        elif step == 0:
            if up:
                return 0.0
            raise XlError("#DIV/0!")
        elif step < 0:
            if x > 0:
                raise XlError("#NUM!")
            # Both negative: CEILING rounds away from zero, FLOOR towards zero.
            return float(dec(x / step).to_integral_value(rounding=ROUND_CEILING if up else ROUND_FLOOR)) * step
        return float(dec(x / step).to_integral_value(rounding=ROUND_CEILING if up else ROUND_FLOOR)) * step
    return "%s(%s,%s%s)" % (fn, fa, s, "" if mode_arg is None else ",%d" % mode_arg), run


def g_math(d):
    fn = R.choice(["ABS", "INT", "SQRT", "MOD", "POWER", "EXP", "LN", "LOG10", "LOG", "SIGN", "SIN", "ATAN", "ATAN2", "RADIANS"])
    (fa, a), (fb, b) = num(d), num(d)
    two = fn in ("MOD", "POWER", "ATAN2", "LOG")

    def run():
        x = number(a())
        y = number(b()) if two else 0.0
        if fn == "MOD":
            if y == 0:
                raise XlError("#DIV/0!")
            z = x - y * math.floor(x / y)
            return 0.0 if abs(z) < 1e-15 * abs(x) else z
        if fn == "POWER":
            if x == 0 and y <= 0:
                raise XlError("#NUM!" if y == 0 else "#DIV/0!")
            if x < 0 and y != int(y):
                root = abs(1 / y)
                if abs(root - round(root)) < 1e-9 and round(root) % 2 == 1:
                    raise Locale("odd root")
                raise XlError("#NUM!")
            try:
                return finite(x ** y)
            except OverflowError:
                raise XlError("#NUM!")
        if fn == "ATAN2":
            if x == 0 and y == 0:
                raise XlError("#DIV/0!")
            return math.atan2(y, x)
        if fn == "LOG":
            if x <= 0 or y <= 0:
                raise XlError("#NUM!")
            if y == 1:
                raise XlError("#DIV/0!")
            return math.log(x) / math.log(y)
        if fn in ("LN", "LOG10"):
            if x <= 0:
                raise XlError("#NUM!")
            return math.log(x) if fn == "LN" else math.log10(x)
        if fn == "SQRT":
            if x < 0:
                raise XlError("#NUM!")
            return math.sqrt(x)
        if fn == "EXP":
            try:
                return math.exp(x)
            except OverflowError:
                raise XlError("#NUM!")
        return {"ABS": abs, "INT": math.floor, "SIGN": lambda v: (v > 0) - (v < 0), "SIN": math.sin, "ATAN": math.atan, "RADIANS": math.radians}[fn](x) * 1.0
    return "%s(%s)" % (fn, fa + ("," + fb if two else "")), run


CRITERIA = [">2", "<=3", "<>0", "=3", "3", "<>", "", "=", "кабель*", "*а*", "<>труба*", "тру?а", "a~*b", "a~b", ">б", "TRUE", "2.5", ">1,5", ">=01.02.2020", "#N/A", "<>x"]


def crit():
    k = R.random()
    if k < 0.7:
        return quoted(R.choice(CRITERIA))
    if k < 0.85:
        n = float(R.randint(0, 5))
        return "%d" % n, lambda: n
    return cell_ref(R.choice([0, 2, 3, 6]))


def ambiguous(pairs):
    """A number of another locale matters only when a number is compared with it, criteria being checked in order."""
    foreign = (">1,5", ">=01.02.2020")
    for row in zip(*[cells(r) for r, _ in pairs]):
        for v, (_, c) in zip(row, pairs):
            if isinstance(c, str) and c in foreign:
                if isinstance(v, float):
                    raise Locale(c)
                break
            if not criterion(c)(v):
                break


def g_if_family(d):
    fn = R.choice(["COUNTIF", "SUMIF", "AVERAGEIF", "COUNTIFS", "SUMIFS", "AVERAGEIFS"])
    many = fn.endswith("S")
    r1, r2 = sorted(R.sample(range(ROWS), 2))
    pairs = [(rng(c, c, r1, r2), crit()) for c in R.sample([0, 1, 2, 3, 6, 7], R.randint(1, 3) if many else 1)]
    values = rng(R.choice([0, 5, 6]), None, r1, r2) if r1 is not None else None
    kind = "count" if fn.startswith("COUNT") else "sum" if fn.startswith("SUM") else "average"
    parts = [x for (a, b) in pairs for x in (a[0], b[0])]
    col = R.choice([0, 5])
    corner = name(r1, col)
    short = not many and kind != "count" and R.random() < 0.5
    if kind != "count":
        parts = [values[0]] + parts if many else parts + [corner if short else values[0]]

    def run():
        got = [(a[1](), b[1]()) for a, b in pairs]
        ambiguous(got)
        safe = [(r, "\0none" if isinstance(c, str) and c in (">1,5", ">=01.02.2020") else c) for r, c in got]
        vals = None if kind == "count" else rng(col, None, r1, r2)[1]() if short else values[1]()
        return conditional(kind, vals, safe)
    return "%s(%s)" % (fn, ",".join(parts)), run


def g_lookup(d):
    fn = R.choice(["VLOOKUP", "VLOOKUP", "HLOOKUP", "MATCH", "INDEX", "INDEXMATCH", "_xlfn.XLOOKUP"])
    r1, r2 = sorted(R.sample(range(ROWS), 2))
    key = R.choice([lambda: cell_ref(0), lambda: cell_ref(2), lambda: cell_ref(4), lambda: cell_ref(1), lambda: quoted(R.choice(["труба*", "Кабель", "3", ">2", "вега", "зз"])), number_literal])()
    if fn == "INDEX":
        i, j = R.randint(1, 5), R.randint(1, 3)
        t = rng(0, 2, r1, r2)

        def run_index():
            m = t[1]()
            if i > len(m):
                raise XlError("#REF!")
            return m[i - 1][j - 1]
        return "INDEX(%s,%d,%d)" % (t[0], i, j), run_index
    approx = R.random() < 0.5
    first = R.choice([1, 4]) if approx else R.choice([0, 1, 2, 3])

    def k():
        v = key[1]()
        if isinstance(v, XlError):
            raise v
        return 0.0 if v is None else v

    def position(line, v):
        at = find_sorted(line, v) if approx else find(line, v, True)
        if at is None:
            raise XlError("#N/A")
        return at
    if fn in ("MATCH", "INDEXMATCH"):
        t = rng(first, None, r1, r2)
        body = "MATCH(%s,%s,%d)" % (key[0], t[0], 1 if approx else 0)
        if fn == "MATCH":
            return body, lambda: position(cells(t[1]()), k()) + 1.0
        u = rng(5, None, r1, r2)
        return "INDEX(%s,%s)" % (u[0], body), lambda: cells(u[1]())[position(cells(t[1]()), k())]
    if fn == "_xlfn.XLOOKUP":
        t, u = rng(first, None, r1, r2), rng(5, None, r1, r2)
        mode = R.choice([0, 0, -1, 1, 2])
        other = R.choice(["", '"нет"'])

        def run_x():
            v, line = k(), cells(t[1]())
            if key[1]() is None:
                raise Locale("blank key")
            at = find(line, v, mode == 2)
            if at is None and mode in (-1, 1):
                best = [(i, x) for i, x in enumerate(line) if x is not None and not isinstance(x, XlError) and rank(x) == rank(v) and order(x, v) == mode]
                for i, x in best:
                    if at is None or order(x, line[at]) == -mode:
                        at = i
            if at is None:
                if other:
                    return "нет"
                raise XlError("#N/A")
            return cells(u[1]())[at]
        return "_xlfn.XLOOKUP(%s,%s,%s,%s,%d)" % (key[0], t[0], u[0], other, mode), run_x
    if fn == "HLOOKUP":
        t = rng(0, COLS - 1, r1, r2)
        idx = R.randint(1, r2 - r1 + 1)

        def run_h():
            m, v = t[1](), k()
            at = find(m[0], v, True)
            if at is None:
                raise XlError("#N/A")
            return m[idx - 1][at]
        return "HLOOKUP(%s,%s,%d,FALSE)" % (key[0], t[0], idx), run_h
    t = rng(first, 6, r1, r2)
    idx = R.randint(1, 8 - first)

    def run_v():
        m, v = t[1](), k()
        if idx > len(m[0]):
            raise XlError("#REF!")
        return m[position([row[0] for row in m], v)][idx - 1]
    tail = R.choice([",TRUE", ""]) if approx else R.choice([",FALSE", ",0"])
    return "VLOOKUP(%s,%s,%d%s)" % (key[0], t[0], idx, tail), run_v


def g_sumproduct(d):
    r1, r2 = sorted(R.sample(range(ROWS), 2))
    a, b, c = rng(0, None, r1, r2), rng(5, None, r1, r2), rng(R.choice([1, 2, 3, 7]), None, r1, r2)
    limit = quoted("труба") if c[0][0] == "C" else (str(R.randint(0, 9)), None)
    lim = "труба" if c[0][0] == "C" else float(limit[0])
    op = R.choice(["=", "<>", ">", "<="])
    form = R.randrange(3)

    def run():
        x, y, z = cells(a[1]()), cells(b[1]()), cells(c[1]())
        if form == 0:
            return sum((p * q for p, q in zip(x, y)), 0.0)
        flags = [1.0 if compare(op, v, lim) else 0.0 for v in z]
        if form == 1:
            return sum((f * p for f, p in zip(flags, x)), 0.0)
        return sum((f * p * q for f, p, q in zip(flags, x, y)), 0.0)
    cond = "(%s%s%s)" % (c[0], op, limit[0])
    return ["SUMPRODUCT(%s,%s)" % (a[0], b[0]), "SUMPRODUCT(%s*%s)" % (cond, a[0]), "SUMPRODUCT(--%s,%s,%s)" % (cond, a[0], b[0])][form], run


def g_if(d):
    (fc, c), (fa, a), (fb, b) = boolean(d), num(d), num(d)

    def run():
        v = a if logical(c()) else b
        return v()
    return "IF(%s,%s,%s)" % (fc, fa, fb), run


def g_iferror(d):
    (fa, a), (fb, b) = num(d), num(0)

    def run():
        try:
            v = a()
            if isinstance(v, XlError):
                raise v
            return v
        except XlError:
            return b()
    return "IFERROR(%s,%s)" % (fa, fb), run


def g_len(d):
    fa, a = string(d)
    return "LEN(%s)" % fa, lambda: float(len(text(a())))


def g_mixed_cell(d):
    fa, a = cell_ref(R.choice([3, 6]))
    return "(%s+1)" % fa, lambda: number(a()) + 1


NUMERIC = [g_binary, g_binary, g_chain, g_aggregate, g_aggregate, g_round, g_round, g_multiple, g_math, g_math, g_if_family, g_if_family, g_if_family,
           g_lookup, g_lookup, g_lookup, g_sumproduct, g_if, g_iferror, g_len, g_mixed_cell]


def boolean(depth):
    kind = R.randrange(6)
    if kind <= 1 or depth <= 0:
        (fa, a), (fb, b), op = R.choice([num(depth - 1), cell_ref()]), R.choice([num(0), cell_ref(), quoted(R.choice(["труба", "3", ""]))]), R.choice(["=", "<>", "<", "<=", ">", ">="])
        return "(%s%s%s)" % (fa, op, fb), lambda: compare(op, a(), b())
    if kind == 2:
        fn = R.choice(["AND", "OR", "_xlfn.XOR"])
        parts = [boolean(depth - 1), boolean(depth - 1), rng(R.choice([2, 3, 7]))]
        R.shuffle(parts)

        def run():
            got = []
            for _, p in parts:
                v = p()
                if isinstance(v, Ref):
                    for x in cells(v):
                        if isinstance(x, XlError):
                            raise x
                        if isinstance(x, (bool, float)):
                            got.append(bool(x))
                else:
                    got.append(logical(v))
            return all(got) if fn == "AND" else any(got) if fn == "OR" else sum(got) % 2 == 1
        return "%s(%s)" % (fn, ",".join(p[0] for p in parts)), run
    if kind == 3:
        fa, a = boolean(depth - 1)
        return "NOT(%s)" % fa, lambda: not logical(a())
    fn = R.choice(["ISNUMBER", "ISBLANK", "ISERROR"])
    fa, a = cell_ref() if R.random() < 0.6 or fn == "ISBLANK" else num(depth - 1)

    def run_is():
        try:
            v = a()
        except XlError as e:
            v = e
        return {"ISNUMBER": isinstance(v, float), "ISBLANK": v is None, "ISERROR": isinstance(v, XlError)}[fn]
    return "%s(%s)" % (fn, fa), run_is


def fmt_number(x, thousands, decimals, optional, percent):
    q = dec(x * 100 if percent else x)
    s = str(abs(q).quantize(Decimal(1).scaleb(-(decimals + optional)), rounding=ROUND_HALF_UP))
    whole, _, frac = s.partition(".")
    while len(frac) > decimals and frac.endswith("0"):
        frac = frac[:-1]
    if thousands:
        whole = "{:,}".format(int(whole))
    if x < 0 and Decimal(s) == 0:
        raise Locale("negative zero")
    return ("-" if x < 0 else "") + whole + ("." + frac if decimals + optional else "") + ("%" if percent else "")


def string(depth):
    kind = R.randrange(7)
    if depth <= 0 or kind == 0:
        return R.choice([lambda: cell_ref(2), lambda: cell_ref(4), lambda: quoted(R.choice(["  a  b ", "Кабель ВВГ 3х1,5", "x"]))])()
    if kind == 1:
        (fa, a), (fb, b) = string(depth - 1), R.choice([string(depth - 1), number_literal(), cell_ref()])
        return "(%s&%s)" % (fa, fb), lambda: text(a()) + text(b())
    if kind == 2:
        fa, a = string(depth - 1)
        fn = R.choice(["UPPER", "LOWER", "TRIM"])
        return "%s(%s)" % (fn, fa), lambda: {"UPPER": str.upper, "LOWER": str.lower, "TRIM": lambda s: " ".join(p for p in s.split(" ") if p)}[fn](text(a()))
    if kind == 3:
        fa, a = string(depth - 1)
        fn, n = R.choice(["LEFT", "RIGHT"]), R.choice([0, 1, 2.9, 5, 50])
        return "%s(%s,%s)" % (fn, fa, n), lambda: text(a())[:int(n)] if fn == "LEFT" else text(a())[max(0, len(text(a())) - int(n)):]
    if kind == 4:
        fa, a = string(depth - 1)
        s, n = R.randint(1, 6), R.randint(0, 6)
        return "MID(%s,%d,%d)" % (fa, s, n), lambda: text(a())[s - 1:s - 1 + n]
    if kind == 5:
        (fa, a), t, d, o, p = num(0), R.random() < 0.5, R.randint(0, 3), R.choice([0, 0, 1, 2]), R.random() < 0.3
        f = ("#,##0" if t else "0") + ("." + "0" * d + "#" * o if d + o else "") + ("%" if p else "")
        return 'TEXT(%s,"%s")' % (fa, f), lambda: fmt_number(number(a()), t, d, o, p)
    parts = [string(depth - 1) for _ in range(2)]
    return "CONCATENATE(%s)" % ",".join(p[0] for p in parts), lambda: "".join(text(p[1]()) for p in parts)


def evaluate(run):
    try:
        v = run()
        if isinstance(v, XlError):
            raise v
        if isinstance(v, bool) or isinstance(v, str):
            return v
        return finite(0.0 if v is None else float(v))
    except XlError as e:
        return {"error": str(e)}
    except Locale:
        return "?"


def encoded(v):
    return {"error": str(v)} if isinstance(v, XlError) else v


def generate(seed, count):
    R.seed(seed)
    books = []
    while count > 0:
        make_grid()
        cases = []
        for _ in range(min(count, 100)):
            f, run = R.choice([num, num, num, boolean, string])(R.randint(1, 3))
            cases.append([f, evaluate(run)])
        count -= len(cases)
        books.append({"cells": {name(r, c): encoded(v) for (r, c), v in GRID.items() if v is not None}, "cases": cases})
    return books


def second_opinion(path):
    import formulas
    import numpy as np
    total = differ = failed = 0
    for book in json.load(open(path, encoding="utf-8")):
        grid = book["cells"]

        def load(ref):
            m = re.fullmatch(r"([A-Z]+)(\d+)(?::([A-Z]+)(\d+))?", ref.split("!")[-1].replace("$", "").replace("'", ""))
            c1, r1, c2, r2 = m.group(1), int(m.group(2)), m.group(3) or m.group(1), int(m.group(4) or m.group(2))
            out = np.empty((r2 - r1 + 1, ord(c2) - ord(c1) + 1), object)
            for r in range(r1, r2 + 1):
                for c in range(ord(c1), ord(c2) + 1):
                    v = grid.get(chr(c) + str(r), formulas.functions.sh.EMPTY)
                    if isinstance(v, dict):
                        v = formulas.functions.XlError(v["error"])
                    out[r - r1, c - ord(c1)] = v
            return out
        for f, expected in book["cases"]:
            if expected == "?":
                continue
            total += 1
            try:
                fn = formulas.Parser().ast("=" + f)[1].compile()
                got = fn(*[load(k) for k in fn.inputs])
                got = np.asarray(got, object).ravel()[0]
            except Exception as e:
                failed += 1
                continue
            want = expected["error"] if isinstance(expected, dict) else expected
            same = str(got) == want if isinstance(expected, dict) else math.isclose(got, want, rel_tol=1e-9, abs_tol=1e-9) if isinstance(want, float) and isinstance(got, (int, float)) else got == want
            if not same:
                differ += 1
                print(f, "expected", want, "formulas gives", got)
    print("compared", total, "different", differ, "not supported there", failed)


if __name__ == "__main__":
    if len(sys.argv) > 2 and sys.argv[1] == "--second-opinion":
        second_opinion(sys.argv[2])
    else:
        seed = int(sys.argv[1]) if len(sys.argv) > 1 else 1
        count = int(sys.argv[2]) if len(sys.argv) > 2 else 600
        sys.stdout.reconfigure(encoding="utf-8")
        json.dump(generate(seed, count), sys.stdout, ensure_ascii=False, separators=(",", ":"))
