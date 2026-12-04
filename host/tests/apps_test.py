"""Shield Compiler: errors point at the right place. Then runs the tools and apps on the real kernel.
Usage: apps_test.py <build dir> <project root>"""
import os, shutil, struct, subprocess, sys, zipfile

build, root = map(os.path.abspath, sys.argv[1:3])
work = f"{build}/appstest"
shutil.rmtree(work, ignore_errors=True)
for d in ("cls", "dex", "keys", "data"): os.makedirs(f"{work}/{d}")
subprocess.run(["javac", "-encoding", "UTF-8", "-d", f"{work}/cls", f"{root}/packages/shield-compiler/src/Main.java"], check=True)
fails = 0


def check(ok, name, extra=""):
    global fails
    print("ok    " if ok else "FAILED", name, "" if ok else extra)
    fails += not ok


def unpack(b):
    out, i = [], 0
    while i < len(b):
        n = struct.unpack_from("<I", b, i)[0]
        out.append(b[i + 4:i + 4 + n])
        i += 4 + n
    return out


def compile_(src, lang="pt"):
    req = b"".join(struct.pack("<I", len(x)) + x for x in (s.encode() for s in (lang, "ana", "1", "p", "p/main.shield", src)))
    r = subprocess.run(["java", "-cp", f"{work}/cls", "Main"], input=req, capture_output=True)
    if r.returncode: return 99, r.stderr.decode(), []
    f = unpack(r.stdout)
    return int(f[0]), f[1].decode(), f[2:]


T = f"{root}/packages/shield-tools/root/usr/share/shield-tools/templates"
for t in sorted(os.listdir(T)):
    st, text, files = compile_('app "x"\n' + open(f"{T}/{t}").read())
    check(st == 0, f"template {t}", text)

S = 'app "X"\nvar total = 0\nvar list = [1]\nscreen\n%s\nend\n'
CASES = [  # code, line, column, part of the message
    ('app "Counter"\n\nvar total = 0\n\nscreen\n    button "Add"\n        total = totl + 1\n    end\nend\n', 7, 17, 'você quis dizer "total"'),
    (S % 'text "a', 5, 6, "não foi fechado"),
    (S % 'text "a {total"', 5, 9, "fechar a chave"),
    (S % 'text "a {totl}"', 5, 10, "não existe"),
    (S % 'txt "a"', 5, 1, '"text"'),
    (S % 'print("a")', 5, 1, "text"),
    (S % 'total = 1', 5, 1, "não pode mudar"),
    (S % 'message("a")', 5, 1, "solta na tela"),
    (S % 'if total = 1\ntext "a"\nend', 5, 10, "=="),
    (S % 'text (1 + 2', 5, 12, "parêntese"),
    (S % 'text 1 +', 5, 9, "Falta um valor"),
    (S % 'text total && 1', 5, 12, "and"),
    (S % 'text upper()', 5, 6, "recebe 1 valor"),
    (S % 'text foo(1)', 5, 6, "função"),
    (S % 'stop', 5, 1, "repetição"),
    (S % 'var x = 1\nbutton "a"\nx = 2\nend', 7, 1, "temporária"),
    (S % 'button "a"\nopen details\nend', 6, 6, "tela"),
    (S % 'text 12abc', 5, 6, "número"),
    (S % 'button "a"\ntext "b"\nend', 6, 1, "dentro de uma tela"),
    ('app "X"\nscreen\n    if 1\n        text "a"\nend\n', 3, 5, '"end"'),
    ('app "X"\nscreen\n    text "a"\n', 2, 1, '"end"'),
    ('app "X"\nscreen\nend\nend\n', 4, 1, "sobrando"),
    ('app "X"\ntotal = 1\nscreen\nend\n', 2, 1, "fora de um bloco"),
    ('app "X"\nvar text = 1\nscreen\nend\n', 2, 5, "palavra da linguagem"),
    ('app "X"\nvar a = 1\nvar a = 2\nscreen\nend\n', 3, 5, "em uso"),
    ('app "X"\nvar a = b\nvar b = 2\nscreen\nend\n', 2, 9, "mais abaixo"),
    ('app "X"\nicon "calculater"\nscreen\nend\n', 2, 6, "calculator"),
    ('app "X"\ncolor "blu"\nscreen\nend\n', 2, 7, "blue"),
    ('screen\nend\n', 1, 1, "nome do aplicativo"),
    ('app "X"\n', 1, 1, "tela"),
    ('', 1, 1, "nome do aplicativo"),
    (S % '"oi"', 5, 1, "começar"),
    (S % '@', 5, 1, "sinal"),
]
for src, line, col, part in CASES:
    st, text, _ = compile_(src)
    where = f"linha {line}, coluna {col}\033"
    n = text.count("Erro em ")
    check(st == 1 and where in text and part in text and n == 1, f"{line}:{col} {part}", "\n" + src + text)

st, text, _ = compile_(S % 'text a1\ntext b1\nbutton "x"\nc1 = 2\nend')
check(text.count("Erro em ") == 3 and "3 erros" in text, "all errors at once", text)
st, text, _ = compile_(S % 'text a1', "en")
check("Error in main.shield, line 5, column 6" in text and "Meaning: " in text, "messages in English", text)
st, text, files = compile_(S % 'button "a"\ntotal = fetch("https://x")\nlocation()\nend')
check(st == 0 and b"permissions=net,location" in b"".join(files), "permissions found by the compiler", text)
import random
random.seed(1)
base = open(f"{T}/todo.shield").read()
crash = ""
reqs = []
for _ in range(60):
    s = list('app "x"\n' + base)
    for _ in range(random.randint(1, 6)):
        i = random.randrange(len(s))
        s[i] = random.choice(["", "\n", '"', "{", "(", "end", "[", s[i] * 2, " "])
    st, text, _ = compile_("".join(s))
    if st not in (0, 1): crash = "".join(s) + text
check(not crash, "random mistakes never break the compiler", crash)

# real system: packages are built, downloaded, checked and used
jar = f"{work}/dex/shield-compiler.dex"
for a in ("arm", "arm64", "x64"): open(f"{work}/dex/tor-{a}.gz", "w").write("not the real Tor")
with zipfile.ZipFile(jar, "w") as z:
    for f in os.listdir(f"{work}/cls"): z.write(f"{work}/cls/{f}", f)
subprocess.run([f"{build}/tools/mkrootfs", f"{root}/rootfs", f"{root}/packages", f"{work}/shieldos.zip", f"{work}/keys", f"{work}/dex", "7"], check=True, stderr=subprocess.DEVNULL)
# an older list, and a newer one with a new version of a package
src = f"{work}/pk"
shutil.copytree(f"{root}/packages", src, ignore=shutil.ignore_patterns("src"))
for d, n in (("old", "5"), ("new", "9")):
    os.makedirs(f"{work}/{d}")
    if d == "new":
        m = open(f"{src}/hello-shield/manifest").read()
        open(f"{src}/hello-shield/manifest", "w").write(m.replace("version=1.0.0", "version=1.0.1"))
    shutil.rmtree(f"{src}/shield-compiler", ignore_errors=True)
    subprocess.run([f"{build}/tools/mkrootfs", f"{root}/rootfs", src, f"{work}/{d}/shieldos.zip", f"{work}/keys", "", n], check=True, stderr=subprocess.DEVNULL)
r = subprocess.run([f"{build}/test_apps", f"{work}/shieldos.zip", f"{work}/data"], stdout=subprocess.DEVNULL, timeout=200)
check(r.returncode == 0, "tools and apps on the real kernel")
sys.exit(1 if fails else 0)
