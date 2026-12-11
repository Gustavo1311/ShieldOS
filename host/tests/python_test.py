#!/usr/bin/env python3
# Shield OS - tests of the Python of the package python (userland/python): each program runs in it
# (test_python, the interpreter with a POSIX Host) and in the CPython of the computer, and what they print
# must be the same: the output, the exit code and the last line of the error (the exception).
import os
import subprocess
import sys
import tempfile

RUNNER = os.path.abspath(sys.argv[1])

CASES = {}


def case(name, src, stdin=""):
    CASES[name] = (src, stdin)


case("arith", r'''
print(1 + 2 * 3, (1 + 2) * 3, 2 ** 10, 2 ** -1, -2 ** 2, 7 // 2, -7 // 2, 7 % 3, -7 % 3, 7.5 % 2)
print(10 / 4, 1 / 3, 0.1 + 0.2, 1e20, 1e-5, 123456789.0 * 10, 3.0, -0.0, 1e16, 2.5e-7)
print(divmod(17, 5), divmod(-17, 5), abs(-3), abs(-2.5), round(2.5), round(3.5), round(2.675, 2), round(1234, -2))
print(int("42"), int("-0x1f", 16), int("0b101", 0), int(3.9), int(-3.9), float("1.5"), float("inf"), str(1.0))
print(5 & 3, 5 | 3, 5 ^ 3, ~5, 1 << 10, -16 >> 2, True + True, 3 == 3.0, 1 < 2 < 3, 1 < 3 < 2)
print(hex(255), oct(8), bin(5), hex(-255), pow(3, 4, 5), pow(2, 0.5), max(3, 7, 1), min([4, 2, 8]))
print(9007199254740993, -9223372036854775807, 7 * -3 // 2, 0.5 == 1/2, float("nan") == float("nan"))
x = 10
x += 5; x -= 2; x *= 3; x //= 2; x %= 7; x **= 2
print(x, 1_000_000, 0o17, 0xff, 1.5e3)
''')

case("strings", r'''
s = "Olá, Mundo"
print(s, len(s), s[0], s[-1], s[1:4], s[::-1], s[::2], s.upper(), s.lower(), s.title())
print(s.find("Mundo"), s.find("x"), s.replace("o", "0"), s.split(", "), " a b  c ".split(), "x".join(["1", "2", "3"]))
print("  pad  ".strip() + "|", "xxhixx".strip("x"), "abc".center(9, "*"), "7".zfill(3), "-7".zfill(4), "ab".ljust(4) + "|")
print("abc".startswith("ab"), "abc".endswith(("x", "c")), "a1".isalnum(), "12".isdigit(), "Ab".isupper(), " ".isspace())
print(repr("it's"), repr('say "hi"'), repr("a\nb\t\\"), repr("é"), str(None), "%d %s %.2f %5s|%-5s|%x %r" % (3, "x", 2.345, "ab", "cd", 255, "q"))
print("{} {} {}".format(1, "a", [1]), "{0}{1}{0}".format("a", "b"), "{x:>5}|{y:<4}|{z:^6}|".format(x=1, y=2, z=3))
v = 3.14159; n = 42; name = "Ana"
print(f"{name!r} tem {n:05d} anos, pi={v:.3f} {n:x} {n:b} {n:,} {1234567.891:,.2f} {0.25:.1%} {n=}")
print(f"{'nested ' + name}", f"{{literal}}", f"{n:>{6}}|", f"{v:10.2e}", f"{-n:+d}", f"{n:+d}")
print("a,b,,c".split(","), "a b c".rsplit(" ", 1), "l1\nl2\r\nl3".splitlines(), "abcabc".count("b"), "abc" * 3)
print("abc" < "abd", "B" < "a", ord("A"), chr(97), chr(233), "ç".upper(), "ÉÀ".lower(), "straße".upper())
print("hello world".partition(" "), "a.b.c".rpartition("."), "x".join("abc"), "tab\tx".expandtabs(4))
print(str(123), str([1, "a"]), str((1,)), str({1, }), "%s" % [1, 2], "%5.1f|" % 3.14159, "%-3d|" % 5, "%%")
print("Hello"[10:], "abc".index("c"), "aaa".replace("a", "b", 2), "  x".lstrip(), "x  ".rstrip() + "|", "AbC".swapcase())
print("é" in "café", "fé" not in "café", "caf" + "é", len("日本語"), "日本語"[1], list("abc"), sorted("cba"))
''')

case("lists_dicts", r'''
a = [3, 1, 2]
a.append(5); a.extend([9, 0]); a.insert(1, 7); a.remove(9)
print(a, a.pop(), a.pop(0), a.index(2), a.count(1), sorted(a), sorted(a, reverse=True), a)
a.sort(); print(a); a.reverse(); print(a, a[::-1], a[1:3], len(a), 2 in a, 8 in a)
b = a[:]; b[0] = 100; print(a, b, a + b, a * 2, [0] * 3)
a[1:3] = ["x", "y", "z"]; print(a); del a[0]; print(a); del a[::2]; print(a)
m = [[1, 2], [3, 4]]; print(m, m[1][0], [r[1] for r in m], [x for r in m for x in r])
d = {"b": 2, "a": 1}
d["c"] = 3; print(d, d["a"], d.get("z"), d.get("z", 0), len(d), "a" in d, list(d), list(d.keys()), list(d.values()))
print(list(d.items()), d.pop("b"), d, d.setdefault("q", 9), d, sorted(d.items()))
d.update({"a": 10}, w=5); print(d, {k: v * 2 for k, v in d.items()}, dict(zip("ab", [1, 2])), dict(x=1))
for k, v in d.items(): print(k, v, end="; ")
print()
s = {3, 1, 2, 3}
s.add(4); s.discard(1); print(sorted(s), 2 in s, len(s), sorted(s | {9}), sorted(s & {2, 3}), sorted(s - {2}), sorted(s ^ {3, 10}))
print({1, 2} <= {1, 2, 3}, {1, 2} < {1, 2}, set(), {x % 3 for x in range(10)}, frozenset([1]) == {1})
t = (1, 2, 3); print(t, t[1], t[-1], t[:2], len(t), t + (4,), t * 2, (1,), (), tuple([1, 2]), t.index(3), t.count(1))
x, y, *z = [1, 2, 3, 4]; print(x, y, z); x, y = y, x; print(x, y); (p, q), r = (1, 2), 3; print(p, q, r)
first, *mid, last = "abcde"; print(first, mid, last)
print(list(range(5)), list(range(2, 10, 3)), list(range(5, 0, -1)), range(10)[2], len(range(0, 10, 3)), 5 in range(10))
print(list(enumerate("ab", 1)), list(zip([1, 2, 3], "ab")), list(map(str, [1, 2])), list(filter(None, [0, 1, "", "a"])))
print(sum([1, 2, 3]), sum([0.1] * 3), any([0, 1]), all([]), max("abc"), min([3, 1], key=lambda v: -v), list(reversed([1, 2, 3])))
nested = {"a": [1, {"b": (2, 3)}]}; print(nested, nested["a"][1]["b"][0])
print(sorted([("b", 2), ("a", 2), ("c", 1)], key=lambda kv: kv[1]), [1, 2] == [1, 2], [1, 2] < [1, 3], (1, 2) < (1, 2, 0))
print(list(d), dict.fromkeys("ab", 0), {**d, "z": 0}, [*range(3), *"ab"])
''')

case("functions", r'''
def f(a, b=2, *args, c=3, **kw):
    return (a, b, args, c, kw)
print(f(1), f(1, 5, 6, 7, c=8, d=9), f(*[1, 2, 3], **{"c": 0, "e": 1}))
def counter():
    n = 0
    def inc(by=1):
        nonlocal n
        n += by
        return n
    return inc
c = counter(); c(); c(); print(c(10))
total = 0
def add(x):
    global total
    total += x
add(5); add(6); print(total)
sq = lambda x: x * x
print(sq(7), (lambda *a: sum(a))(1, 2, 3), sorted(["bb", "a", "ccc"], key=len))
def fib(n): return n if n < 2 else fib(n - 1) + fib(n - 2)
print([fib(i) for i in range(15)])
def deco(fn):
    def wrap(*a, **k):
        print("antes", fn.__name__)
        return fn(*a, **k)
    return wrap
@deco
def hello(name): return "oi " + name
print(hello("ana"))
def kwonly(*, x, y=1): return x + y
print(kwonly(x=2), kwonly(y=5, x=1))
def pos(a, b, /, c): return a + b + c
print(pos(1, 2, c=3))
def defaults(x, acc=[]):
    acc.append(x); return acc
print(defaults(1), defaults(2))
def gen_like(n): return [i for i in range(n) if i % 2]
print(gen_like(10), sum(x * x for x in range(4)), max((len(w), w) for w in ["aa", "b"]))
def doc():
    """documentação"""
    return doc.__doc__
print(doc(), fib.__name__, callable(fib), callable(3))
print((lambda: (yield_ := 5))(), [y := 10, y * 2])
''')

case("classes", r'''
class Animal:
    count = 0
    def __init__(self, name):
        self.name = name
        Animal.count += 1
    def speak(self): return "..."
    def __str__(self): return f"{type(self).__name__}({self.name})"
    def __repr__(self): return f"<{self.name}>"
class Dog(Animal):
    def __init__(self, name, breed):
        super().__init__(name)
        self.breed = breed
    def speak(self): return "au " + super().speak()
d = Dog("rex", "vira-lata"); a = Animal("gato")
print(d, a, [d, a], d.speak(), a.speak(), Animal.count, isinstance(d, Animal), issubclass(Dog, Animal), type(d) is Dog)
print(d.breed, getattr(d, "name"), hasattr(d, "x"), getattr(d, "x", 0))
setattr(d, "x", 5); print(d.x, Dog.__name__, Dog.__mro__ if False else "mro")
class Vec:
    def __init__(self, x, y): self.x, self.y = x, y
    def __add__(self, o): return Vec(self.x + o.x, self.y + o.y)
    def __mul__(self, k): return Vec(self.x * k, self.y * k)
    def __rmul__(self, k): return self * k
    def __eq__(self, o): return isinstance(o, Vec) and (self.x, self.y) == (o.x, o.y)
    def __lt__(self, o): return (self.x, self.y) < (o.x, o.y)
    def __len__(self): return 2
    def __getitem__(self, i): return (self.x, self.y)[i]
    def __iter__(self): return iter((self.x, self.y))
    def __contains__(self, v): return v in (self.x, self.y)
    def __bool__(self): return bool(self.x or self.y)
    def __hash__(self): return hash((self.x, self.y))
    def __repr__(self): return f"Vec({self.x}, {self.y})"
v = Vec(1, 2) + Vec(3, 4)
print(v, v * 2, 3 * v, v == Vec(4, 6), v != Vec(0, 0), len(v), v[0], list(v), 6 in v, bool(Vec(0, 0)), sorted([Vec(2, 0), Vec(1, 5)]))
print({Vec(1, 1): "a"}[Vec(1, 1)], max([Vec(1, 1), Vec(0, 9)]))
class Temp:
    def __init__(self): self._c = 0
    @property
    def c(self): return self._c
    @c.setter
    def c(self, v):
        if v < -273: raise ValueError("frio demais")
        self._c = v
    @staticmethod
    def info(): return "temp"
    @classmethod
    def make(cls): return cls()
t = Temp.make(); t.c = 25; print(t.c, Temp.info(), t.info(), type(t).__name__)
try:
    t.c = -300
except ValueError as e:
    print("erro:", e)
class Stack:
    def __init__(self): self.items = []
    def push(self, x): self.items.append(x); return self
    def __len__(self): return len(self.items)
s = Stack().push(1).push(2); print(len(s), s.items, bool(s))
class Count:
    def __init__(self, n): self.n = n; self.i = 0
    def __iter__(self): return self
    def __next__(self):
        if self.i >= self.n: raise StopIteration
        self.i += 1
        return self.i
print(list(Count(3)), [x * 2 for x in Count(2)])
class A:
    def who(self): return "A"
class B(A):
    def who(self): return "B" + super().who()
class C(A):
    def who(self): return "C" + super().who()
class D(B, C):
    def who(self): return "D" + super().who()
print(D().who(), [k.__name__ for k in D.__mro__])
class Ctx:
    def __enter__(self): print("entra"); return self
    def __exit__(self, *a): print("sai", a[0].__name__ if a[0] else None); return True
with Ctx() as c:
    raise KeyError("x")
print("depois", vars(Vec(1, 2)), Vec(1, 2).__dict__)
''')

case("exceptions", r'''
def risky(n):
    if n == 0: raise ZeroDivisionError("zero!")
    if n == 1: raise ValueError("um")
    return 10 / n
for n in (0, 1, 2):
    try:
        r = risky(n)
    except ZeroDivisionError as e:
        print("zde", e)
    except (ValueError, TypeError) as e:
        print("val", e, type(e).__name__, e.args)
    else:
        print("ok", r)
    finally:
        print("fim", n)
class MeuErro(Exception):
    def __init__(self, code): super().__init__(f"codigo {code}"); self.code = code
try:
    raise MeuErro(7)
except Exception as e:
    print(e, e.code, repr(e), isinstance(e, MeuErro))
try:
    try:
        {}["k"]
    except KeyError as e:
        raise RuntimeError("embrulho") from e
except RuntimeError as e:
    print(e, repr(e.__cause__))
def f():
    try:
        return "try"
    finally:
        print("finally roda")
print(f())
for exc in (lambda: [][1], lambda: {}["a"], lambda: int("x"), lambda: 1 / 0, lambda: None.x, lambda: undefined_name, lambda: "a" + 1, lambda: [].pop(), lambda: 2 ** 0.5 + "s"):
    try:
        exc()
    except Exception as e:
        print(type(e).__name__, "|", e)
try:
    assert 1 == 2, "falhou"
except AssertionError as e:
    print("assert", e)
try:
    raise
except RuntimeError as e:
    print("re-raise:", e)
while True:
    try:
        break
    finally:
        print("break finally")
x = 0
try:
    x = 1
except:
    pass
print(x)
import sys
try:
    sys.exit(3)
except SystemExit as e:
    print("exit", e.code)
''')

case("loops", r'''
for i in range(3):
    for j in range(3):
        if j == 2: break
        if i == j: continue
        print(i, j)
else:
    print("for else")
n = 0
while n < 5:
    n += 1
    if n == 10: break
else:
    print("while else", n)
for i in []: pass
else: print("vazio")
i = 0
while True:
    i += 1
    if i > 3: break
print(i, [i for i in range(3)], i)
for a, (b, c) in [(1, (2, 3)), (4, (5, 6))]: print(a + b + c)
words = "the quick brown fox jumps over the lazy dog the end".split()
freq = {}
for w in words: freq[w] = freq.get(w, 0) + 1
print(sorted(freq.items(), key=lambda kv: (-kv[1], kv[0]))[:3])
matrix = [[i * 3 + j for j in range(3)] for i in range(3)]
print(matrix, [list(r) for r in zip(*matrix)], [row[::-1] for row in matrix if sum(row) > 3])
x = 5
print("pos" if x > 0 else "neg", x if x else 0, not x, x and 0, x or 0, None or "d", [] or {} or "fim")
match_like = {1: "um", 2: "dois"}
print(match_like.get(2, "?"))
''')

case("modules", r'''
import math, random, time, sys, os, json, string, functools, itertools
from math import sqrt as raiz, pi
from collections_test_fake import nothing
''')

case("modules_ok", r'''
import math, random, sys, os, json, string, functools, itertools
from math import sqrt as raiz, pi
print(raiz(16), round(pi, 5), math.floor(-2.5), math.ceil(2.1), math.gcd(12, 18), math.factorial(10), math.isclose(0.1 + 0.2, 0.3), math.log(8, 2), math.hypot(3, 4), math.inf > 10**18)
random.seed(1); r = random.random(); print(0 <= r < 1, 1 <= random.randint(1, 6) <= 6, random.choice([7]), sorted(random.sample(range(5), 5)))
print(type(sys.argv), sys.version_info[0], sys.platform != "", os.path.join("a", "b", "c.txt"), os.path.splitext("x/y.tar.gz"), os.path.basename("/a/b.py"), os.path.dirname("/a/b.py"))
data = {"nome": "Ana", "idade": 30, "notas": [9.5, 8], "ativo": True, "x": None}
s = json.dumps(data); print(s, json.loads(s) == data, json.dumps(data, indent=2, sort_keys=True), json.dumps("é"), json.dumps("é", ensure_ascii=False))
print(json.loads('{"a": [1, 2.5, "x\\u00e9", true, null]}'), string.ascii_lowercase[:5], string.digits)
print(functools.reduce(lambda a, b: a * b, range(1, 6)), list(itertools.permutations("abc", 2))[:3], list(itertools.combinations([1, 2, 3], 2)), list(itertools.product("ab", repeat=2)))
print(list(itertools.islice(itertools.count(5, 2), 4)), list(itertools.chain([1], (2, 3))), list(itertools.accumulate([1, 2, 3])), [(k, list(g)) for k, g in itertools.groupby("aabbbc")])
@functools.lru_cache(maxsize=None)
def fib(n): return n if n < 2 else fib(n - 1) + fib(n - 2)
print(fib(80))
p = functools.partial(int, base=2); print(p("1010"))
print(os.getcwd() != "", os.path.exists("/"), os.path.isdir("/"), "PATH" in os.environ or True)
''')

case("files", r'''
import os
with open("t.txt", "w") as f:
    f.write("linha 1\n")
    f.write("linha 2\nlinha 3")
with open("t.txt") as f:
    print(repr(f.read()))
with open("t.txt", "a") as f:
    print("extra", file=f)
for line in open("t.txt"):
    print(line.rstrip())
f = open("t.txt"); print(f.readline(), end=""); print(f.readlines()); f.close()
print(os.path.getsize("t.txt"), "t.txt" in os.listdir("."))
os.mkdir("sub"); os.rename("t.txt", "sub/u.txt"); print(os.listdir("sub")); os.remove("sub/u.txt"); os.rmdir("sub"); print(os.path.exists("sub"))
try:
    open("nao_existe.txt")
except FileNotFoundError as e:
    print("FNF", e.errno, e.filename)
open("v.txt", "w").write("a\nb\n"); print(len(open("v.txt").readlines()))
with open("mod_local.py", "w") as f:
    f.write("VALOR = 42\ndef dobro(x):\n    return 2 * x\n")
''')

case("import_local", r'''
with open("helper_mod.py", "w") as f:
    f.write("VALOR = 42\ndef dobro(x):\n    return 2 * x\nprint('importado', __name__)\n")
import helper_mod
from helper_mod import dobro, VALOR
import helper_mod as hm
print(helper_mod.VALOR, dobro(21), VALOR, hm is helper_mod)
if __name__ == "__main__":
    print("principal")
''')

case("input", r'''
nome = input("Seu nome: ")
idade = int(input())
print(f"Olá {nome}, ano que vem você terá {idade + 1}")
try:
    input()
except EOFError:
    print("EOF")
''', stdin="Ana\n30\n")

case("traceback", r'''
def a(): b()
def b(): c()
def c(): return {}["falta"]
a()
''')

case("syntax_error", r'''
print("ok")
def f(:
    pass
''')

case("indent_error", "if True:\nprint(1)\n")

case("name_error", "print(nome_que_nao_existe)\n")

case("recursion", r'''
import sys
def r(n): return r(n + 1)
try:
    r(0)
except RecursionError as e:
    print("RecursionError", "recursion" in str(e))
sys.setrecursionlimit(3000)
def depth(n): return 0 if n == 0 else 1 + depth(n - 1)
print(depth(2500))
''')

case("bigint", "print(2 ** 62 + (2 ** 62 - 1))\nprint(2 ** 63)\n")

case("unsupported", "def g():\n    yield 1\n")

case("exit_code", "import sys\nprint('antes')\nsys.exit(4)\n")

case("misc", r'''
print(type(1), type("a"), type([]), type(None), type(1.0), type(True), type(len), type(int))
print(isinstance(True, int), isinstance(1, (str, float)), int.__name__, None is None, [] is not [], id(1) == id(1))
a = [1, 2]; b = a; b.append(3); print(a, a is b, a == [1, 2, 3])
print(1 if [] else 2, bool(""), bool("0"), bool([0]), bool(0.0), bool(None))
print(repr(1.0), repr(0.1), repr(1/3), repr(1e100), repr(123456789012345678.0), 2.0 ** 60, 10 ** 15 * 1.0, 1e15 + 0.3)
print(sorted([3, 1, 2], key=lambda x: -x), sorted({"b": 1, "a": 2}), list(map(lambda x, y: x + y, [1, 2], [3, 4])))
print("".join(reversed("abc")), "-".join(str(i) for i in range(3)), [*"ab"], {*[1, 1]}, print.__name__)
x = [1, 2, 3, 4, 5, 6]
print(x[::2], x[1::2], x[-2:], x[:-2], x[10:], x[-10:2], x[4:1:-1])
del x[1:3]; print(x)
print(hash("a") == hash("a"), hash(1) == hash(1.0), {1: "a", 1.0: "b"}, round(-0.5), round(1.5), round(0.125, 2))
print(eval("1 + 2 * 3"), eval("[x for x in 'ab']"))
exec("z = 5\nprint('exec', z)")
print(chr(0x1F600), len(chr(0x1F600)), ascii("é"), "%c" % 65, format(3.14159, ".2f"), format(42, "08b"), format("x", "^5"))
g = (i * 2 for i in range(3)); print(next(g), list(g))
it = iter([1, 2]); print(next(it), next(it), next(it, "fim"))
print(all(x > 0 for x in [1, 2]), sum(1 for _ in range(10)), dict(enumerate("ab")), list(zip(*[(1, "a"), (2, "b")])))
class P: pass
p = P(); p.a = 1; print(p.a, P.__name__, isinstance(p, object), str(type(p)).startswith("<class"))
print(divmod(7.5, 2), 7.5 // 2, -7.5 // 2, int("  12  "), float(" 3.5 "), str(-0.0), 0.1 * 3, 100 / 3)
print(max([]) if False else "ok", min((), default=0), sorted([[2, 1], [1, 2]]), (1, "a") < (1, "b"))
print(f"{3!s:>4}|{'x'!r}|{[1, 2]}|{ {'a': 1}['a'] }|{1 + 1 = }")
print("multi"
      "line", """triple
quoted""", r"raw\n", b"" if False else "nobytes")
''')

case("closure_scope", r'''
x = "global"
def outer():
    x = "outer"
    def inner():
        return x
    return inner()
print(outer(), x)
def make():
    fs = []
    for i in range(3):
        fs.append(lambda i=i: i)
    return [f() for f in fs]
print(make())
def make2():
    return [lambda: i for i in range(3)]
print([f() for f in make2()])
def unbound():
    print(y)
    y = 1
try:
    unbound()
except UnboundLocalError as e:
    print("UnboundLocalError")
class K:
    v = 1
    w = [v * 2]
    def m(self): return K.v
print(K.w, K().m())
''')

failures = []
work = tempfile.mkdtemp(prefix="pytest-")
for name, (src, stdin) in CASES.items():
    results = []
    for which, cmd in (("cpython", [sys.executable, "-E", "-s"]), ("shield", [RUNNER])):
        d = os.path.join(work, name + "-" + which)
        os.makedirs(d, exist_ok=True)
        path = os.path.join(d, "prog.py")
        with open(path, "w") as f:
            f.write(src)
        p = subprocess.run(cmd + ["prog.py"], cwd=d, input=stdin, capture_output=True, text=True, timeout=60)
        err = [l for l in p.stderr.strip().splitlines() if l.strip()]
        results.append((p.stdout, p.returncode, err[-1] if err else "", p.stderr))
    (out_c, rc_c, last_c, _), (out_s, rc_s, last_s, full_s) = results
    if name == "unsupported":  # yield is not in this Python: it must say so clearly
        ok = rc_s == 1 and "SyntaxError" in last_s and "yield" in full_s
    elif name in ("syntax_error", "indent_error"):
        ok = rc_s == rc_c and out_s == out_c and last_s.split(":")[0] == last_c.split(":")[0] and "line 3" in full_s if name == "syntax_error" else rc_s == rc_c and last_s.split(":")[0] == last_c.split(":")[0]
    elif name == "bigint":  # no big integers here: a clear OverflowError instead of a wrong number
        ok = out_s == out_c.splitlines(True)[0] and rc_s == 1 and last_s.startswith("OverflowError")
    elif name == "modules":
        ok = rc_s == rc_c and last_s == last_c
    else:
        ok = out_s == out_c and rc_s == rc_c and last_s == last_c
    if name == "traceback":
        ok = ok and 'line 5, in <module>' in full_s and 'line 4, in c' in full_s and full_s.startswith("Traceback (most recent call last):")
    print(("ok   " if ok else "FAIL ") + name)
    if not ok:
        failures.append(name)
        import difflib
        sys.stdout.writelines(difflib.unified_diff(out_c.splitlines(True), out_s.splitlines(True), "cpython", "shield"))
        print(f"  exit: cpython {rc_c}, shield {rc_s}\n  error cpython: {last_c}\n  error shield:  {last_s}")
        if full_s and full_s.strip() != last_s:
            print("  shield stderr:\n" + full_s)

if failures:
    print("falharam:", ", ".join(failures))
    sys.exit(1)
print("todos os", len(CASES), "casos iguais ao CPython")
