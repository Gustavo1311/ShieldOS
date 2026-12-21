"""Java compiler: errors point at the right place. Then runs the tools and apps on the real kernel.
Usage: apps_test.py <build dir> <project root>"""
import os, shutil, struct, subprocess, sys, zipfile

build, root = map(os.path.abspath, sys.argv[1:3])
work = f"{build}/appstest"
shutil.rmtree(work, ignore_errors=True)
for d in ("cls", "dex", "keys", "data"): os.makedirs(f"{work}/{d}")
subprocess.run(["javac", "-encoding", "UTF-8", "-d", f"{work}/cls", f"{root}/packages/java/src/Main.java"], check=True)
subprocess.run([f"{root}/tools/build_java.sh", f"{work}/dex/java.lib"], check=True)
library = open(f"{work}/dex/java.lib", "rb").read()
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


def compile_(src, lang="pt", app="name=X\n"):
    req = b"".join(struct.pack("<I", len(x)) + x for x in [library] + [s.encode() for s in (lang, "ana", "1", "p", "p/Main.java", src, "p/app.txt", app)])
    r = subprocess.run(["java", "-XX:TieredStopAtLevel=1", "-cp", f"{work}/cls", "Main"], input=req, capture_output=True)
    if r.returncode: return 99, r.stderr.decode(), []
    f = unpack(r.stdout)
    return int(f[0]), f[1].decode(), f[2:]


T = f"{root}/packages/shield-tools/root/usr/share/shield-tools/templates"
for t in sorted(os.listdir(T)):
    st, text, files = compile_(open(f"{T}/{t}").read())
    check(st == 0 and b"permissions=\n" in b"".join(files), f"template {t}", text)

S = "import shield.*;\npublic class Main extends App {\nint total = 0;\npublic void screen() {\n%s\n}\n}\n"
CASES = [  # code, line, column, part of the message
    (S % 'text(totl);', 5, 6, '"totl" não existe'),
    (S % 'text("a);', 5, 6, "não foi fechado"),
    (S % 'txt("a");', 5, 1, '"txt" não existe'),
    (S % 'int x = "a";', 5, 9, "não combinam"),
    (S % 'Strin x = null;', 5, 1, 'classe "Strin"'),
    (S % 'int x; text(x);', 5, 13, "ainda não tem valor"),
    (S % 'text("a")', 5, 9, 'Falta ";"'),
    (S % 'progress();', 5, 1, "não combinam"),
    (S % 'int x = 1; button("a", () -> text(x)); x = 2;', 5, 35, "muda de valor"),
    (S % 'Thread.sleep(5);', 5, 1, "precisa ser tratado"),
    (S % 'int total = 1; int total = 2;', 5, 20, "já está em uso"),
    ("import shield.*;\nimport java.utl.*;\npublic class Main extends App { public void screen() {} }\n", 2, 8, "não foi encontrada"),
    ("import shield.*;\npublic class Main extends App { }\n", 2, 14, "Falta criar o método"),
    ("import android.os.Build;\npublic class Main { public static void main(String[] a) {} }\n", 1, 8, "não foi encontrada"),
]
for src, line, col, part in CASES:
    st, text, _ = compile_(src)
    check(st == 1 and f"linha {line}, coluna {col}\033" in text and part in text, f"{line}:{col} {part}", "\n" + src + text)

st, text, _ = compile_(S % "text(a1);\ntext(b1);")
check(text.count("Erro em ") == 2 and "2 erros" in text, "all errors at once", text)
st, text, _ = compile_(S % "text(a1);", "en")
check("Error in Main.java, line 5, column 6" in text and "Meaning: " in text, "messages in English", text)
st, text, files = compile_(S % 'Shield.fetch("https://x"); Shield.location(); Shield.read("/home/ana/x"); Shield.run("ls");')
check(st == 0 and b"permissions=commands,files,location,net\n" in b"".join(files), "permissions found by the compiler", text)
st, text, files = compile_(S % 'var l = new java.util.ArrayList<String>(); l.stream().map(x -> switch (x) { case "a" -> 1; default -> 2; }).forEach(this::text);')
check(st == 0, "modern Java", text)
for app, part in (("icon=nada", "ícone"), ("color=nada", "cor"), ("version=x", "version"), ("name=!!", "name")):
    st, text, _ = compile_(S % "", app=app)
    check(st == 1 and part in text, f"app.txt: {app}", text)
st, text, files = compile_(S % "", app="name=X\\npermissions=files\nabout=a\\nb\n")
check(st == 0 and b"permissions=\n" in b"".join(files), "app.txt cannot add lines to the manifest", text)
import random
random.seed(1)
base = open(f"{T}/todo.java").read()
crash = ""
for _ in range(25):
    s = list(base)
    for _ in range(random.randint(1, 6)):
        i = random.randrange(len(s))
        s[i] = random.choice(["", "\n", '"', "{", "(", "}", "[", s[i] * 2, " "])
    st, text, _ = compile_("".join(s))
    if st not in (0, 1): crash = "".join(s) + text
check(not crash, "random mistakes never break the compiler", crash)

# real system: packages are built, downloaded, checked and used
jar = f"{work}/dex/java.dex"
for a in ("arm", "arm64", "x64"): open(f"{work}/dex/tor-{a}.gz", "w").write("not the real Tor")
open(f"{work}/dex/shield-security.dex", "w").write("modulo")  # a part of the system, for "cannot be removed"
# Véu and Shield GL: libraries of their packages, built for this computer (programs/CMakeLists.txt)
import gzip, platform
arch = {"aarch64": "arm64", "arm64": "arm64"}.get(platform.machine(), "arm" if platform.machine().startswith("arm") else "x64")
os.makedirs(f"{work}/dex/native/{arch}")
for l in ("sxweb", "sxgl", "sxjava", "sxpython"):
    open(f"{work}/dex/native/{arch}/{l}.so.gz", "wb").write(gzip.compress(open(f"{build}/programs/{l}.so", "rb").read(), 1, mtime=0))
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
        # a new version of a native program arrives only in its package: the system stays the same
        m = open(f"{src}/shield-mesa/manifest").read()
        open(f"{src}/shield-mesa/manifest", "w").write(m.replace("version=1.2.0", "version=1.2.1"))
        # and a package made for a newer system (more functions in the ABI) is not installed here
        os.makedirs(f"{src}/futuro/root/usr/share/doc")
        open(f"{src}/futuro/manifest", "w").write("name=futuro\nversion=1.0.0\ntitle=Futuro\nauthor=Teste\nlicense=MIT\ndescription=precisa de um sistema mais novo\nrelocatable=no\nabi=1.9999\n")
        open(f"{src}/futuro/root/usr/share/doc/futuro.txt", "w").write("x\n")
    for x in ("java", "shield-security", "shield-ui", "shield-touchscreen", "shield-calendar", "shield-notify", "shield-net", "system-locales",
              "system-update", "update-center", "shield-usb", "shield-disks", "app-mail"):  # code that is not built here
        shutil.rmtree(f"{src}/{x}", ignore_errors=True)
    libs = f"{work}/libs"  # only the libraries: the apps in Java are not built here
    if not os.path.exists(libs): shutil.copytree(f"{work}/dex/native", f"{libs}/native")
    # the newer list is made with the list of the installed system: what did not change keeps its version
    previous = [f"{work}/packages/packages.idx"] if d == "new" else []
    subprocess.run([f"{build}/tools/mkrootfs", f"{root}/rootfs", src, f"{work}/{d}/shieldos.zip", f"{work}/keys", libs if d == "new" else "", n] + previous,
                   check=True, stderr=subprocess.DEVNULL)
cached = [x.split("/")[-1] for x in zipfile.ZipFile(f"{work}/new/shieldos.zip").namelist() if "/var/cache/spi/" in "/" + x]
check("shield-browser-1.5.7.spi" in cached and "hello-shield-1.0.1.spi" in cached,
      "a package whose content did not change keeps its version in the next build; a changed one gets a new one")
# two halves, each on a system of its own, side by side
runs = {p: subprocess.Popen([f"{build}/test_apps", f"{work}/shieldos.zip", f"{work}/data-{p}", p], stdout=subprocess.DEVNULL,
                            stderr=open(f"{work}/{p}.log", "wb")) for p in ("programs", "veu")}
for p, r in runs.items():
    try:
        code = r.wait(timeout=800)
    except subprocess.TimeoutExpired:
        r.kill()
        code = -1
    sys.stderr.write(open(f"{work}/{p}.log", encoding="utf-8", errors="replace").read())
    check(code == 0, f"tools and apps on the real kernel: {p}")
sys.exit(1 if fails else 0)
