import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.jar.Attributes;
import java.util.jar.JarOutputStream;
import java.util.jar.Manifest;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * javac, java and jar, like the ones of the JDK, on top of the compiler (ECJ) and the converter to Android (D8).
 * The commands in /usr/bin are scripts that call this tool with --javac, --java or --jar, the arguments of the
 * person and, after --shield-files, the files inside the folders they named: the tool only receives files.
 * Programs run on the Android runtime, in the isolated process of every Java program of Shield OS.
 */
final class Jdk {
    static final List<String> MODES = Arrays.asList("--javac", "--java", "--jar");
    private static final String LISTED = "--shield-files";
    private static final String VERSION = "15";
    private static final Pattern PACKAGE = Pattern.compile("^\\s*package\\s+([\\w.]+)\\s*;", Pattern.MULTILINE);

    private final Build b;
    private final Map<String, byte[]> files = new LinkedHashMap<>();  // what the tool received, by normalized path
    private final List<String> args = new ArrayList<>(), listed = new ArrayList<>();
    private final StringBuilder out = new StringBuilder();
    private final ByteArrayOutputStream written = new ByteArrayOutputStream();

    private Jdk(Build b, String[] a, Map<String, byte[]> received) {
        this.b = b;
        boolean after = false;
        for (int i = 1; i < a.length; i++) {
            if (!after && a[i].equals(LISTED)) after = true;
            else (after ? listed : args).add(a[i]);
        }
        for (Map.Entry<String, byte[]> e : received.entrySet()) files.put(norm(e.getKey()), e.getValue());
    }

    static byte[] run(boolean en, String[] a, Map<String, byte[]> received, Map<String, byte[]> library) throws Exception {
        Jdk j = new Jdk(new Build(en, library), a, received);
        int status = a[0].equals("--javac") ? j.javac() : a[0].equals("--java") ? j.java() : j.jar();
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        Build.put(o, Build.utf(String.valueOf(status)), Build.utf(j.out.toString()));
        o.write(j.written.toByteArray());
        return o.toByteArray();
    }

    private String m(String pt, String en) { return b.m(pt, en); }

    // ---------- paths and files ----------

    /** Without "." and repeated slashes; ".." goes up when it can. "" is the current folder. */
    static String norm(String p) {
        List<String> parts = new ArrayList<>();
        for (String s : p.split("/")) {
            if (s.isEmpty() || s.equals(".")) continue;
            if (s.equals("..") && !parts.isEmpty() && !parts.get(parts.size() - 1).equals("..")) parts.remove(parts.size() - 1);
            else parts.add(s);
        }
        return (p.startsWith("/") ? "/" : "") + String.join("/", parts);
    }

    private static String join(String dir, String name) {
        String d = norm(dir);
        return d.isEmpty() ? name : d.endsWith("/") ? d + name : d + "/" + name;
    }

    private byte[] file(String path) { return files.get(norm(path)); }

    private int missing(String tool, String path) {
        out.append(tool).append(": ").append(m("não foi possível ler " + path + ": o arquivo não existe ou é grande demais (até 1 MB cada, 4 MB no total).\n",
                "cannot read " + path + ": the file does not exist or is too large (up to 1 MB each, 4 MB in all).\n"));
        return 1;
    }

    private void write(String path, byte[] data, boolean program) {
        Build.put(written, Build.utf(path), Build.utf(program ? "x" : "-"), data);
    }

    private static byte[] all(ZipInputStream z) throws IOException {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        for (int n; (n = z.read(buf)) > 0; ) o.write(buf, 0, n);
        return o.toByteArray();
    }

    /** The entries of a .jar (or .zip), in order; folders are left out. */
    private static Map<String, byte[]> unzip(byte[] jar) throws IOException {
        Map<String, byte[]> m = new LinkedHashMap<>();
        try (ZipInputStream z = new ZipInputStream(new ByteArrayInputStream(jar))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) if (!e.isDirectory()) m.put(e.getName(), all(z));
        }
        return m;
    }

    /** Classes of the files after --shield-files (.class, .jar), by internal name, as in java/util/List. */
    private Map<String, byte[]> classpath() throws IOException {
        Map<String, byte[]> c = new LinkedHashMap<>();
        for (String path : listed) {
            byte[] data = file(path);
            if (data == null) continue;
            if (path.endsWith(".class")) add(c, data);
            else if (path.endsWith(".jar") || path.endsWith(".zip"))
                for (Map.Entry<String, byte[]> e : unzip(data).entrySet())
                    if (e.getKey().endsWith(".class") && !e.getKey().startsWith("META-INF/") && !e.getKey().endsWith("module-info.class")) add(c, e.getValue());
        }
        return c;
    }

    private static void add(Map<String, byte[]> c, byte[] data) {
        try {
            String name = new Build.Pool(data).self;
            if (name != null && !name.isEmpty()) c.put(name, data);
        } catch (IOException | RuntimeException e) {
            // not a class file
        }
    }

    private static void packages(java.util.Set<String> into, String dotted) {
        for (int i = dotted.indexOf('.'); i >= 0; i = dotted.indexOf('.', i + 1)) into.add(dotted.substring(0, i));
        if (!dotted.isEmpty()) into.add(dotted);
    }

    // ---------- javac ----------

    private int javac() throws IOException {
        String dir = null;
        List<String> sources = new ArrayList<>();
        for (int i = 0; i < args.size(); i++) {
            String a = args.get(i);
            if (a.equals("-d")) {
                if (++i >= args.size()) return usage("javac");
                dir = args.get(i);
            } else if (Arrays.asList("-cp", "-classpath", "--class-path", "-sourcepath", "--source-path", "-encoding", "--release", "-source", "--source", "-target", "--target").contains(a)) i++;
            else if (a.equals("-version") || a.equals("--version")) {
                out.append("javac ").append(VERSION).append(m(" (Shield OS: compilador ECJ)\n", " (Shield OS: ECJ compiler)\n"));
                return 0;
            } else if (a.equals("-help") || a.equals("--help") || a.equals("-h") || a.equals("-?")) return usage("javac") - 2;
            else if (a.startsWith("-g") || a.startsWith("-X") || a.startsWith("-implicit") || Arrays.asList("-nowarn", "-deprecation", "-verbose", "-parameters", "-Werror").contains(a)) {
                // nothing to do: line numbers always go into the classes, warnings are not shown
            } else if (a.startsWith("-") || a.startsWith("@")) {
                out.append("javac: ").append(m("opção desconhecida: ", "unknown option: ")).append(a).append("\n");
                return 2;
            } else if (a.endsWith(".java")) sources.add(a);
            else {
                out.append("javac: ").append(m("não é um arquivo .java: ", "not a .java file: ")).append(a).append("\n");
                return 2;
            }
        }
        if (sources.isEmpty()) return usage("javac");
        for (String s : sources) {
            byte[] data = file(s);
            if (data == null) return missing("javac", s);
            String text = new String(data, StandardCharsets.UTF_8).replace("\r\n", "\n");
            b.sources.put(s, text);
            Matcher p = PACKAGE.matcher(text);
            if (p.find()) packages(b.packages, p.group(1));
        }
        b.classpath.putAll(classpath());
        for (String name : b.classpath.keySet()) if (name.contains("/")) packages(b.packages, name.substring(0, name.lastIndexOf('/')).replace('/', '.'));
        b.jdk = true;
        b.compile();
        if (!b.problems.isEmpty()) {
            out.append(b.report());
            return 1;
        }
        for (Map.Entry<String, byte[]> c : b.classes.entrySet()) {
            String name = c.getKey(), path;
            if (dir != null) path = join(dir, name + ".class");
            else {  // like javac without -d: next to its source
                String src = b.origin.getOrDefault(name, ""), simple = name.substring(name.lastIndexOf('/') + 1) + ".class";
                path = src.contains("/") ? join(src.substring(0, src.lastIndexOf('/')), simple) : simple;
            }
            write(path, c.getValue(), false);
        }
        return 0;
    }

    // ---------- java ----------

    private int java() throws Exception {
        if (!args.isEmpty() && (args.get(0).equals("-version") || args.get(0).equals("--version"))) {
            out.append("java ").append(VERSION).append(m(" (Shield OS: bytecode convertido para o Android Runtime)\n", " (Shield OS: bytecode converted for the Android Runtime)\n"));
            return 0;
        }
        if (args.size() < 2 || (args.get(1).equals("-jar") && args.size() < 3)) return usage("java");
        String target = args.get(0), main;
        Map<String, byte[]> classes = classpath();
        if (args.get(1).equals("-jar")) {
            String jar = args.get(2);
            byte[] data = file(jar);
            if (data == null) return missing("java", jar);
            byte[] mf = unzip(data).get("META-INF/MANIFEST.MF");
            main = mf == null ? null : new Manifest(new ByteArrayInputStream(mf)).getMainAttributes().getValue(Attributes.Name.MAIN_CLASS);
            if (main == null || main.trim().isEmpty()) {
                out.append("java: ").append(m(jar + " não diz qual é a classe principal (Main-Class no META-INF/MANIFEST.MF). Crie com: jar cfe " + jar + " pacote.Classe ...\n",
                        jar + " does not say which is the main class (Main-Class in META-INF/MANIFEST.MF). Create it with: jar cfe " + jar + " package.Class ...\n"));
                return 1;
            }
            main = main.trim();
        } else main = args.get(1);
        if (main.endsWith(".class")) main = main.substring(0, main.length() - 6);
        if (main.endsWith(".java")) {
            out.append("java: ").append(m("compile antes com: javac " + main + "\n", "compile it first with: javac " + main + "\n"));
            return 1;
        }
        main = main.replace('/', '.');
        if (!main.matches("[\\p{L}_$][\\p{L}\\p{N}_$]*(\\.[\\p{L}_$][\\p{L}\\p{N}_$]*)*") || !classes.containsKey(main.replace('.', '/'))) {
            out.append(m("Erro: não foi possível encontrar a classe principal " + main + ". Confira o nome (com o pacote, como pacote.Classe) e o -cp.\n",
                    "Error: could not find the main class " + main + ". Check the name (with the package, as package.Class) and the -cp.\n"));
            return 1;
        }
        // shield.Start runs the class that shield.Launch names
        Build launch = new Build(b.en, b.library);
        launch.jdk = true;
        launch.sources.put("shield/Launch.java", "package shield;\n\nfinal class Launch {\n    static final String MAIN = \"" + main + "\";\n\n    private Launch() {}\n}\n");
        launch.compile();
        byte[] l = launch.classes.get("shield/Launch");
        if (l == null) throw new IllegalStateException(launch.report());
        classes.put("shield/Launch", l);
        ByteArrayOutputStream program = new ByteArrayOutputStream();
        program.write(Build.utf("#!native javavm console\n"));
        program.write(Build.code(classes, b.library));
        write(target, program.toByteArray(), true);
        return 0;
    }

    // ---------- jar ----------

    private int jar() throws IOException {
        if (args.isEmpty()) return usage("jar");
        String op = args.get(0).startsWith("-") ? args.get(0).substring(1) : args.get(0);
        if (op.equals("-version") || op.equals("version")) {
            out.append("jar ").append(VERSION).append(" (Shield OS)\n");
            return 0;
        }
        if (op.equals("h") || op.equals("-help") || op.equals("help")) return usage("jar") - 2;
        char mode = 0;
        for (char c : op.toCharArray()) {
            if ("ctx".indexOf(c) >= 0) {
                if (mode != 0) return usage("jar");
                mode = c;
            } else if ("vfem0M".indexOf(c) < 0) {
                out.append("jar: ").append(m("opção desconhecida: ", "unknown option: ")).append(c).append("\n");
                return 2;
            }
        }
        if (mode == 0) return usage("jar");
        if (op.indexOf('f') < 0) {
            out.append("jar: ").append(m("use a opção f com o nome do arquivo, como em: jar cf app.jar classes\n", "use the f option with the file name, as in: jar cf app.jar classes\n"));
            return 2;
        }
        int next = 1;
        String jar = null, manifest = null, entry = null;
        for (char c : op.toCharArray()) {
            if ("fme".indexOf(c) < 0) continue;
            if (next >= args.size()) return usage("jar");
            String v = args.get(next++);
            if (c == 'f') jar = v;
            else if (c == 'm') manifest = v;
            else entry = v;
        }
        List<String> rest = args.subList(next, args.size());
        boolean verbose = op.indexOf('v') >= 0;
        if (mode == 'c') return create(jar, manifest, entry, rest, verbose, op.indexOf('M') < 0);
        byte[] data = file(jar);
        if (data == null) return missing("jar", jar);
        Map<String, byte[]> entries;
        try {
            entries = unzip(data);
        } catch (IOException e) {
            out.append("jar: ").append(jar).append(m(" não é um arquivo .jar válido.\n", " is not a valid .jar file.\n"));
            return 1;
        }
        for (Map.Entry<String, byte[]> e : entries.entrySet()) {
            String name = e.getKey();
            if (!rest.isEmpty() && rest.stream().noneMatch(r -> name.equals(norm(r)) || name.startsWith(norm(r) + "/"))) continue;
            if (mode == 't') {
                out.append(name).append("\n");
                continue;
            }
            String safe = norm(name);
            if (safe.isEmpty() || safe.startsWith("/") || safe.startsWith("..") || name.contains("\\")) {  // would write outside the folder
                out.append("jar: ").append(m("ignorado (fora da pasta): ", "skipped (outside the folder): ")).append(name).append("\n");
                continue;
            }
            write(safe, e.getValue(), false);
            if (verbose) out.append(m("  extraído: ", "  inflated: ")).append(safe).append("\n");
        }
        return 0;
    }

    private int create(String jar, String manifest, String entry, List<String> inputs, boolean verbose, boolean withManifest) throws IOException {
        if (inputs.isEmpty() && entry == null && manifest == null) return usage("jar");
        StringBuilder text = new StringBuilder();
        if (manifest != null) {
            byte[] mf = file(manifest);
            if (mf == null) return missing("jar", manifest);
            text.append(new String(mf, StandardCharsets.UTF_8).replace("\r\n", "\n"));
            if (text.length() > 0 && text.charAt(text.length() - 1) != '\n') text.append('\n');
        }
        if (text.indexOf("Manifest-Version:") < 0) text.insert(0, "Manifest-Version: 1.0\n");
        if (text.indexOf("Created-By:") < 0) text.append("Created-By: Shield OS\n");
        Manifest mf = new Manifest(new ByteArrayInputStream(text.toString().getBytes(StandardCharsets.UTF_8)));
        if (entry != null) mf.getMainAttributes().put(Attributes.Name.MAIN_CLASS, entry.replace('/', '.'));
        Map<String, byte[]> entries = new LinkedHashMap<>();
        String base = null, own = norm(jar), mfPath = manifest == null ? null : norm(manifest);
        for (int i = 0; i < inputs.size(); i++) {
            String x = inputs.get(i);
            if (x.equals("-C")) {
                if (++i >= inputs.size()) return usage("jar");
                base = norm(inputs.get(i));
                continue;
            }
            String full = norm(base == null ? x : join(base, x));
            boolean found = false;
            for (Map.Entry<String, byte[]> f : files.entrySet()) {
                String k = f.getKey();
                if (!(full.isEmpty() || k.equals(full) || k.startsWith(full + "/")) || k.equals(own) || k.equals(mfPath)) continue;
                String name = k;
                if (base != null && !base.isEmpty()) {
                    if (!k.startsWith(base + "/")) continue;
                    name = k.substring(base.length() + 1);
                }
                while (name.startsWith("/")) name = name.substring(1);
                if (name.isEmpty() || name.equalsIgnoreCase("META-INF/MANIFEST.MF")) continue;
                entries.put(name, f.getValue());
                found = true;
            }
            if (!found) {
                out.append("jar: ").append(x).append(m(": não encontrado (ou grande demais: até 1 MB cada, 4 MB no total)\n", ": not found (or too large: up to 1 MB each, 4 MB in all)\n"));
                return 1;
            }
        }
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        try (JarOutputStream j = withManifest ? new JarOutputStream(o, mf) : new JarOutputStream(o)) {
            if (verbose && withManifest) out.append(m("  manifesto adicionado\n", "  added manifest\n"));
            for (Map.Entry<String, byte[]> e : entries.entrySet()) {
                j.putNextEntry(new ZipEntry(e.getKey()));
                j.write(e.getValue());
                j.closeEntry();
                if (verbose) out.append(m("  adicionado: ", "  adding: ")).append(e.getKey()).append("\n");
            }
        }
        write(jar, o.toByteArray(), false);
        return 0;
    }

    // ---------- help ----------

    private int usage(String tool) {
        switch (tool) {
            case "javac":
                out.append(m("uso: javac [-d pasta] [-cp caminho] arquivos.java...\n  compila para arquivos .class; sem -d, cada .class fica ao lado do seu .java\n",
                        "usage: javac [-d folder] [-cp path] files.java...\n  compiles into .class files; without -d, each .class goes next to its .java\n"));
                break;
            case "java":
                out.append(m("uso: java [-cp caminho] pacote.Classe [argumentos...]\n       java -jar arquivo.jar [argumentos...]\n  caminho: pastas e arquivos .jar separados por :\n",
                        "usage: java [-cp path] package.Class [arguments...]\n       java -jar file.jar [arguments...]\n  path: folders and .jar files separated by :\n"));
                break;
            default:
                out.append(m("uso: jar cf arquivo.jar [-C pasta] arquivos...    cria\n     jar cfe arquivo.jar pacote.Classe arquivos...  cria com a classe principal\n"
                                + "     jar tf arquivo.jar                             lista\n     jar xf arquivo.jar [nomes...]                  extrai\n  v: mostra o que fez; m: usa um manifesto seu\n",
                        "usage: jar cf file.jar [-C folder] files...    create\n       jar cfe file.jar package.Class files...  create with the main class\n"
                                + "       jar tf file.jar                         list\n       jar xf file.jar [names...]              extract\n  v: shows what it did; m: uses your own manifest\n"));
        }
        out.append(m("  mais em: man ", "  more in: man ")).append(tool).append("\n");
        return 2;
    }
}
