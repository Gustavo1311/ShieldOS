import org.eclipse.jdt.core.compiler.CategorizedProblem;
import org.eclipse.jdt.core.compiler.IProblem;
import org.eclipse.jdt.internal.compiler.ClassFile;
import org.eclipse.jdt.internal.compiler.Compiler;
import org.eclipse.jdt.internal.compiler.DefaultErrorHandlingPolicies;
import org.eclipse.jdt.internal.compiler.IProblemFactory;
import org.eclipse.jdt.internal.compiler.batch.CompilationUnit;
import org.eclipse.jdt.internal.compiler.classfmt.ClassFileReader;
import org.eclipse.jdt.internal.compiler.classfmt.ClassFormatException;
import org.eclipse.jdt.internal.compiler.env.ICompilationUnit;
import org.eclipse.jdt.internal.compiler.env.INameEnvironment;
import org.eclipse.jdt.internal.compiler.env.NameEnvironmentAnswer;
import org.eclipse.jdt.internal.compiler.impl.CompilerOptions;
import org.eclipse.jdt.internal.compiler.problem.DefaultProblem;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.text.Normalizer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collection;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Properties;
import java.util.TreeMap;
import java.util.TreeSet;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;

/**
 * Compiles the .java files of a project and creates the tree of its .spi package.
 * Every problem is reported with its place, what it means and how to solve it, in the language of the system.
 */
public final class Build {
    private static final List<String> ICONS = Arrays.asList(("activity archive battery calculator camera check copy download edit file flash folder grid home info language "
            + "location lock media mic moon music net package palette play plus power repeat restart save search sensors settings shield shuffle speed sun terminal text "
            + "timer trash user users vibrator video").split(" "));
    private static final List<String> PACKAGES = Arrays.asList(("shield java java.io java.lang java.lang.annotation java.lang.invoke java.lang.ref java.lang.reflect java.math java.net "
            + "java.nio java.nio.channels java.nio.charset java.nio.file java.nio.file.attribute java.security java.security.cert java.security.interfaces java.security.spec java.sql java.text "
            + "java.time java.time.chrono java.time.format java.time.temporal java.time.zone java.util java.util.concurrent java.util.concurrent.atomic java.util.concurrent.locks "
            + "java.util.function java.util.jar java.util.logging java.util.prefs java.util.regex java.util.stream java.util.zip "
            + "javax javax.crypto javax.crypto.interfaces javax.crypto.spec javax.net javax.net.ssl javax.xml javax.xml.parsers").split(" "));
    private static final Map<String, String> COLORS = new LinkedHashMap<>();
    /** Method of the API and the permission it needs. The kernel checks them again when the program runs. */
    private static final String[] PERMISSIONS = {"run:commands", "fetch:net", "fetchBytes:net", "location:location", "sensor:sensors", "vibrate:vibrator"};
    private static final List<String> FILES = Arrays.asList("read", "readBytes", "write", "append", "list", "makeFolder", "delete", "move", "exists");

    static {
        String[] c = {"blue", "3584E4", "teal", "2190A4", "green", "3A944A", "yellow", "C88800", "orange", "ED5B00", "red", "E62D42", "pink", "D56199", "purple", "9141AC", "gray", "6F8396"};
        for (int i = 0; i < c.length; i += 2) COLORS.put(c[i], c[i + 1]);
    }

    final boolean en;
    final Map<String, byte[]> library;
    final Map<String, String> sources = new LinkedHashMap<>();
    final Map<String, byte[]> classes = new LinkedHashMap<>();
    /** The source file of each class compiled (javac writes the .class next to it). */
    final Map<String, String> origin = new HashMap<>();
    final List<CategorizedProblem> problems = new ArrayList<>();
    private final Properties templates = new Properties();
    /** javac of the JDK (Jdk.java): every java.* and javax.* package, and the classes of the classpath. */
    boolean jdk;
    final Map<String, byte[]> classpath = new HashMap<>();  // by internal name, as in java/util/List
    final java.util.Set<String> packages = new java.util.HashSet<>();

    Build(boolean en, Map<String, byte[]> library) throws IOException {
        this.en = en;
        this.library = library;
        templates.load(new ByteArrayInputStream(library.get("org/eclipse/jdt/internal/compiler/problem/messages.properties")));
    }

    String m(String pt, String english) { return en ? english : pt; }

    static byte[] utf(String s) { return s.getBytes(StandardCharsets.UTF_8); }

    // ---------- known classes ----------

    private final class Known implements INameEnvironment {
        private final Map<String, NameEnvironmentAnswer> seen = new HashMap<>();

        private String join(char[][] c) {
            StringBuilder b = new StringBuilder();
            if (c != null) for (char[] x : c) b.append(b.length() > 0 ? "." : "").append(x);
            return b.toString();
        }

        private NameEnvironmentAnswer find(String name) {
            if (seen.containsKey(name)) return seen.get(name);
            NameEnvironmentAnswer a = null;
            try {
                byte[] b = classpath.get(name.replace('.', '/'));
                if (b == null) b = library.get("api/" + name.replace('.', '/') + ".class");
                if (b == null && (name.startsWith("java.") || name.startsWith("javax."))) b = Stubs.of(Class.forName(name, false, Object.class.getClassLoader()));
                if (b != null) a = new NameEnvironmentAnswer(new ClassFileReader(b, name.toCharArray()), null);
            } catch (ClassNotFoundException | LinkageError e) {
                // does not exist
            } catch (IOException | ClassFormatException e) {
                throw new IllegalStateException(name, e);
            }
            seen.put(name, a);
            return a;
        }

        @Override public NameEnvironmentAnswer findType(char[][] name) { return find(join(name)); }

        @Override
        public NameEnvironmentAnswer findType(char[] name, char[][] pack) { return find((pack != null && pack.length > 0 ? join(pack) + "." : "") + new String(name)); }

        @Override
        public boolean isPackage(char[][] parent, char[] name) {
            String p = join(parent), s = (p.isEmpty() ? "" : p + ".") + new String(name);
            if (PACKAGES.contains(s) || packages.contains(s)) return true;
            if (!jdk || !(s.equals("java") || s.equals("javax") || s.startsWith("java.") || s.startsWith("javax."))) return false;
            try {  // a class is not a package (java.util.Map.Entry)
                Class.forName(s, false, Object.class.getClassLoader());
                return false;
            } catch (ClassNotFoundException | LinkageError e) {
                return true;
            }
        }

        @Override public void cleanup() {}
    }

    private final IProblemFactory factory = new IProblemFactory() {
        @Override
        public CategorizedProblem createProblem(char[] file, int id, String[] args, String[] shown, int severity, int start, int end, int line, int column) {
            return createProblem(file, id, args, 0, shown, severity, start, end, line, column);
        }

        @Override
        public CategorizedProblem createProblem(char[] file, int id, String[] args, int more, String[] shown, int severity, int start, int end, int line, int column) {
            return new DefaultProblem(file, getLocalizedMessage(id, more, shown), id, shown, severity, start, end, line, column);
        }

        @Override public Locale getLocale() { return Locale.ENGLISH; }
        @Override public String getLocalizedMessage(int id, String[] args) { return getLocalizedMessage(id, 0, args); }

        @Override
        public String getLocalizedMessage(int id, int more, String[] args) {
            String t = templates.getProperty(String.valueOf(id & IProblem.IgnoreCategoriesMask), "");
            if (args != null) for (int i = 0; i < args.length; i++) t = t.replace("{" + i + "}", String.valueOf(args[i]));
            return t.replace("''", "'");
        }
    };

    void compile() {
        Map<String, String> o = new HashMap<>();
        for (String k : new String[] {CompilerOptions.OPTION_Source, CompilerOptions.OPTION_Compliance, CompilerOptions.OPTION_TargetPlatform}) o.put(k, "15");
        o.put(CompilerOptions.OPTION_LineNumberAttribute, CompilerOptions.GENERATE);
        o.put(CompilerOptions.OPTION_SourceFileAttribute, CompilerOptions.GENERATE);
        ICompilationUnit[] units = new ICompilationUnit[sources.size()];
        int n = 0;
        for (Map.Entry<String, String> s : sources.entrySet()) units[n++] = new CompilationUnit(s.getValue().toCharArray(), s.getKey(), "UTF-8");
        new Compiler(new Known(), DefaultErrorHandlingPolicies.proceedWithAllProblems(), new CompilerOptions(o), r -> {
            if (r.getProblems() != null) for (CategorizedProblem p : r.getProblems()) if (p.isError()) problems.add(p);
            for (ClassFile f : r.getClassFiles()) {
                classes.put(new String(f.fileName()), f.getBytes());
                origin.put(new String(f.fileName()), new String(r.getFileName()));
            }
        }, factory).compile(units);
    }

    // ---------- problems ----------

    /** What happened, what it means and how to solve it. */
    private String[] explain(CategorizedProblem p) {
        String[] a = p.getArguments() == null ? new String[0] : p.getArguments();
        String x = a.length > 0 ? a[0] : "", y = a.length > 1 ? a[1] : "";
        switch (p.getID()) {
            case IProblem.UnresolvedVariable: case IProblem.UndefinedName:
                return new String[] {m("\"" + x + "\" não existe.", "\"" + x + "\" does not exist."), m("o código usa um nome que não foi criado, ou que só existe em outro bloco.", "the code uses a name that was not created, or that only exists in another block."),
                        m("confira a escrita (maiúsculas contam) ou crie antes, como em: int " + x + " = 0;", "check the spelling (capital letters count) or create it first, as in: int " + x + " = 0;")};
            case IProblem.UndefinedType: case IProblem.ImportNotFound:
                return new String[] {m("A classe \"" + x + "\" não foi encontrada.", "The class \"" + x + "\" was not found."), m("o nome está errado ou falta dizer de onde ela vem.", "the name is wrong or where it comes from is missing."),
                        m("confira a escrita ou acrescente um import no começo do arquivo, como import java.util.*;", "check the spelling or add an import at the top of the file, such as import java.util.*;")};
            case IProblem.UndefinedMethod:
                return new String[] {m("O método \"" + y + "\" não existe em " + x + ".", "The method \"" + y + "\" does not exist in " + x + "."), m("o código chama algo que ninguém criou.", "the code calls something nobody created."), m("confira a escrita ou crie o método.", "check the spelling or create the method.")};
            case IProblem.UndefinedField:
                return new String[] {m("\"" + x + "\" não existe aqui.", "\"" + x + "\" does not exist here."), m("esse objeto não tem nada com esse nome.", "this object has nothing with that name."), m("confira a escrita.", "check the spelling.")};
            case IProblem.ParameterMismatch:
                return new String[] {m("Os valores de \"" + y + "\" não combinam.", "The values of \"" + y + "\" do not match."), m("o método espera: ", "the method expects: ") + (a.length > 2 && !a[2].isEmpty() ? a[2] : m("nenhum valor", "no values")),
                        m("ajuste a quantidade e o tipo dos valores entre os parênteses.", "adjust the number and the type of the values between the parentheses.")};
            case IProblem.TypeMismatch:
                return new String[] {m("Os tipos não combinam: ", "The types do not match: ") + x + " → " + y + ".", m("um valor do tipo " + x + " não cabe onde se espera " + y + ".", "a value of type " + x + " does not fit where " + y + " is expected."),
                        m("converta o valor, como em Integer.parseInt(texto) ou String.valueOf(numero).", "convert the value, as in Integer.parseInt(text) or String.valueOf(number).")};
            case IProblem.UninitializedLocalVariable:
                return new String[] {m("\"" + x + "\" ainda não tem valor.", "\"" + x + "\" has no value yet."), m("a variável foi criada, mas pode ser usada antes de receber um valor.", "the variable was created, but it may be used before receiving a value."), m("dê um valor ao criar, como = 0 ou = \"\".", "give it a value when creating it, such as = 0 or = \"\".")};
            case IProblem.ShouldReturnValue:
                return new String[] {m("Falta devolver um valor.", "A value is not returned."), m("o método promete um " + x + ", mas pode terminar sem devolver.", "the method promises a " + x + ", but it may end without returning one."), m("acrescente um return no fim.", "add a return at the end.")};
            case IProblem.UnhandledException:
                return new String[] {m("O erro " + x + " precisa ser tratado.", "The error " + x + " has to be handled."), m("este comando pode falhar, e o Java exige dizer o que fazer.", "this command may fail, and Java requires saying what to do."), m("coloque dentro de try { ... } catch (" + x + " e) { ... }", "put it inside try { ... } catch (" + x + " e) { ... }")};
            case IProblem.RedefinedLocal: case IProblem.DuplicateField: case IProblem.RedefinedArgument:
                return new String[] {m("\"" + (p.getID() == IProblem.DuplicateField ? y : x) + "\" já está em uso.", "\"" + (p.getID() == IProblem.DuplicateField ? y : x) + "\" is already in use."), m("dois valores no mesmo lugar não podem ter o mesmo nome.", "two values in the same place cannot have the same name."), m("escolha outro nome para um deles.", "choose another name for one of them.")};
            case IProblem.OuterLocalMustBeEffectivelyFinal: case IProblem.OuterLocalMustBeFinal:
                return new String[] {m("\"" + x + "\" muda de valor e não pode ser usada aqui.", "\"" + x + "\" changes and cannot be used here."), m("ações guardadas para depois só usam variáveis locais que não mudam.", "actions kept for later only use local variables that do not change."), m("crie a variável na classe, fora do método.", "create the variable in the class, outside the method.")};
            case IProblem.CodeCannotBeReached:
                return new String[] {m("Este código nunca roda.", "This code never runs."), m("um comando acima sempre interrompe antes.", "a command above always stops before it."), m("apague ou mude a ordem.", "delete it or change the order.")};
            case IProblem.UnterminatedString:
                return new String[] {m("Este texto não foi fechado.", "This text was never closed."), m("todo texto começa e termina com aspas, na mesma linha.", "every text starts and ends with quotes, on the same line."), m("coloque \" no fim do texto.", "put \" at the end of the text.")};
            case IProblem.AbstractMethodMustBeImplemented:
                return new String[] {m("Falta criar o método " + x + ".", "The method " + x + " is missing."), m("quem usa " + (a.length > 2 ? a[2] : "App") + " precisa ter esse método.", "whoever uses " + (a.length > 2 ? a[2] : "App") + " needs this method."), m("crie o método na sua classe, com public.", "create the method in your class, with public.")};
            case IProblem.StaticMethodRequested: case IProblem.NonStaticFieldFromStaticInvocation: case IProblem.NonStaticAccessToStaticMethod:
                return new String[] {m("Isto não pode ser usado em um método static.", "This cannot be used in a static method."), m("ele pertence a um objeto, e static roda sem nenhum.", "it belongs to an object, and static runs without one."), m("acrescente static nele também, ou crie um objeto com new.", "add static to it too, or create an object with new.")};
            case IProblem.PublicClassMustMatchFileName:
                return new String[] {m("A classe pública \"" + y + "\" está no arquivo errado.", "The public class \"" + y + "\" is in the wrong file."), m("o arquivo precisa ter o mesmo nome da classe.", "the file needs the same name as the class."), m("mude o nome do arquivo para " + y + ".java.", "rename the file to " + y + ".java.")};
            case IProblem.ParsingErrorInsertToComplete: case IProblem.ParsingErrorInsertToCompletePhrase: case IProblem.ParsingErrorInsertToCompleteScope: case IProblem.ParsingErrorInsertTokenAfter: case IProblem.ParsingErrorInsertTokenBefore:
                return new String[] {m("Falta \"" + x + "\" aqui.", "\"" + x + "\" is missing here."), m("o Java não entende o código sem isso.", "Java does not understand the code without it."), m("acrescente " + x + " neste ponto.", "add " + x + " at this point.")};
            case IProblem.ParsingErrorDeleteToken: case IProblem.ParsingErrorDeleteTokens: case IProblem.ParsingErrorOnKeywordNoSuggestion: case IProblem.ParsingErrorNoSuggestion: case IProblem.ParsingError: case IProblem.ParsingErrorNoSuggestionForTokens:
            case IProblem.ParsingErrorUnexpectedEOF: case IProblem.ParsingErrorMisplacedConstruct: case IProblem.ParsingErrorReplaceTokens: case IProblem.ParsingErrorInvalidToken: case IProblem.ParsingErrorMergeTokens:
                return new String[] {m("O código não está bem escrito aqui.", "The code is not well written here."), p.getMessage(), m("veja se falta ou sobra ; ( ) { } perto deste ponto.", "check whether a ; ( ) { } is missing or left over near this point.")};
            default:
                return new String[] {p.getMessage(), m("o Java não aceita este código como está.", "Java does not accept this code as it is."), m("a frase acima, em inglês, é a mensagem original do compilador Java.", "the sentence above is the original message of the Java compiler.")};
        }
    }

    private static String spaces(int n) {
        char[] c = new char[Math.max(0, n)];
        Arrays.fill(c, ' ');
        return new String(c);
    }

    String report() {
        // one per line: the others usually come from it
        Map<String, CategorizedProblem> first = new TreeMap<>();
        for (CategorizedProblem p : problems) first.putIfAbsent(new String(p.getOriginatingFileName()) + String.format(Locale.ROOT, ":%07d", p.getSourceLineNumber()), p);
        StringBuilder b = new StringBuilder();
        int shown = 0;
        for (CategorizedProblem p : first.values()) {
            if (++shown > 20) break;
            String file = new String(p.getOriginatingFileName()), src = sources.get(file), num = String.valueOf(p.getSourceLineNumber());
            int at = Math.max(0, Math.min(p.getSourceStart(), src.length())), from = src.lastIndexOf('\n', at - 1) + 1, to = src.indexOf('\n', at);
            if (to < 0) to = src.length();
            String line = src.substring(from, to), e[] = explain(p);
            int col = at - from, len = Math.max(1, Math.min(p.getSourceEnd() + 1, to) - at);
            b.append("\033[1;31m").append(m("Erro em ", "Error in ")).append(file).append(m(", linha ", ", line ")).append(num).append(m(", coluna ", ", column ")).append(col + 1).append("\033[0m\n\n");
            b.append("  \033[90m").append(num).append(" |\033[0m ").append(line.replace('\t', ' ')).append("\n  ").append(spaces(num.length())).append(" \033[90m|\033[0m ").append(spaces(col)).append("\033[1;31m");
            for (int i = 0; i < len; i++) b.append('^');
            b.append("\033[0m\n\n\033[1m").append(e[0]).append("\033[0m\n");
            b.append("\033[33m").append(m("Significado: ", "Meaning: ")).append("\033[0m").append(e[1]).append("\n");
            b.append("\033[32m").append(m("Como resolver: ", "How to fix: ")).append("\033[0m").append(e[2]).append("\n\n");
        }
        int n = first.size();
        return b.append(n == 1 ? m("1 erro encontrado.", "1 error found.") : m(n + " erros encontrados.", n + " errors found.")).append("\n").toString();
    }

    // ---------- program ----------

    /** Names and references inside a .class file. */
    static final class Pool {
        final String[] text;
        final int[] a, b;
        final byte[] tag;
        String parent = "", self = "";

        Pool(byte[] c) throws IOException {
            java.io.DataInputStream in = new java.io.DataInputStream(new ByteArrayInputStream(c));
            in.readLong();
            int n = in.readUnsignedShort();
            text = new String[n];
            a = new int[n];
            b = new int[n];
            tag = new byte[n];
            for (int i = 1; i < n; i++) {
                tag[i] = in.readByte();
                switch (tag[i]) {
                    case 1: text[i] = in.readUTF(); break;
                    case 3: case 4: in.readInt(); break;
                    case 5: case 6: in.readLong(); i++; break;
                    case 7: case 8: case 16: case 19: case 20: a[i] = in.readUnsignedShort(); break;
                    case 15: in.readByte(); in.readUnsignedShort(); break;
                    default: a[i] = in.readUnsignedShort(); b[i] = in.readUnsignedShort();
                }
            }
            in.readUnsignedShort();
            self = text[a[in.readUnsignedShort()]];
            int p = in.readUnsignedShort();
            if (p > 0) parent = text[a[p]];
        }
    }

    private boolean window() throws IOException {
        String c = "Main";
        for (int i = 0; i < 50 && classes.containsKey(c); i++) c = new Pool(classes.get(c)).parent;
        return c.equals("shield/App");
    }

    private Collection<String> permissions(String wanted) throws IOException {
        TreeSet<String> out = new TreeSet<>();
        for (byte[] c : classes.values()) {
            Pool p = new Pool(c);
            for (int i = 1; i < p.tag.length; i++) {
                if (p.tag[i] == 8) {  // a path outside the folder of the program
                    String s = p.text[p.a[i]];
                    if (s.startsWith("/") && !s.startsWith("/dev/") && s.length() > 1) out.add("?");
                }
                if (p.tag[i] != 10 || !p.text[p.a[p.a[i]]].equals("shield/Shield")) continue;
                String name = p.text[p.a[p.b[i]]];
                for (String x : PERMISSIONS) if (x.startsWith(name + ":")) out.add(x.substring(name.length() + 1));
                if (name.equals("home")) out.add("?");
                if (FILES.contains(name)) out.add("!");
            }
        }
        if (out.remove("?") & out.remove("!")) out.add("files");
        for (String w : wanted.split("[ ,]+")) if (w.matches("files|commands|net|location|sensors|vibrator")) out.add(w);
        return out;
    }

    private byte[] code() throws Exception { return code(classes, library); }

    /** The program as the system runs it: .dex on the phone, .jar on a computer (tests), with the shield API. */
    static byte[] code(Map<String, byte[]> classes, Map<String, byte[]> library) throws Exception {
        List<byte[]> all = new ArrayList<>(classes.values());
        Map<String, byte[]> named = new LinkedHashMap<>(classes);
        for (Map.Entry<String, byte[]> e : library.entrySet())
            if (e.getKey().startsWith("api/") && e.getKey().endsWith(".class")) {
                all.add(e.getValue());
                named.put(e.getKey().substring(4, e.getKey().length() - 6), e.getValue());
            }
        if (System.getProperty("java.vm.name", "").equals("Dalvik")) return Dex.of(all);
        ByteArrayOutputStream o = new ByteArrayOutputStream();  // on a computer the tests run a .jar
        try (JarOutputStream j = new JarOutputStream(o)) {
            for (Map.Entry<String, byte[]> e : named.entrySet()) {
                j.putNextEntry(new JarEntry(e.getKey() + ".class"));
                j.write(e.getValue());
            }
        }
        return o.toByteArray();
    }

    private static String slug(String s) {
        return Normalizer.normalize(s, Normalizer.Form.NFD).replaceAll("\\p{M}", "").toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]+", "-").replaceAll("^-+|-+$", "");
    }

    static void put(ByteArrayOutputStream o, byte[]... all) {
        for (byte[] b : all) {
            for (int i = 0; i < 4; i++) o.write(b.length >> (8 * i));
            o.write(b, 0, b.length);
        }
    }

    static byte[] answer(int status, String text) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        put(o, utf(String.valueOf(status)), utf(text));
        return o.toByteArray();
    }

    /** One line of the values the installer reads. */
    private static String line(String s) { return s.replaceAll("[\\r\\n]+", " ").trim(); }

    public static byte[] run(boolean en, String user, String[] args, Map<String, byte[]> files, Map<String, byte[]> library) throws Exception {
        if (args.length > 0 && Jdk.MODES.contains(args[0])) return Jdk.run(en, args, files, library);
        Build b = new Build(en, library);
        if (args.length == 0) return answer(2, b.m("uso: shield-compiler <pasta do projeto>\n", "usage: shield-compiler <project folder>\n"));
        String dir = args[0].replaceAll("(?<=.)/+$", "");
        if (dir.endsWith(".java")) return answer(2, b.m("Informe a pasta do projeto, e não um arquivo.\n", "Give the project folder, not a file.\n"));
        Properties app = new Properties();
        for (Map.Entry<String, byte[]> f : files.entrySet()) {
            String name = f.getKey().substring(f.getKey().lastIndexOf('/') + 1);
            if (name.endsWith(".java")) b.sources.put(name, new String(f.getValue(), StandardCharsets.UTF_8).replace("\r\n", "\n"));
            if (name.equals("app.txt")) app.load(new InputStreamReader(new ByteArrayInputStream(f.getValue()), StandardCharsets.UTF_8));
        }
        if (!b.sources.containsKey("Main.java")) return answer(1, "shield-compiler: " + b.m("não há Main.java em ", "there is no Main.java in ") + args[0] + "\n"
                + b.m("Crie um projeto com: shield-tools new meu-app\n", "Create a project with: shield-tools new my-app\n"));

        String title = line(app.getProperty("name", dir.substring(dir.lastIndexOf('/') + 1))), id = slug(title), icon = line(app.getProperty("icon", "package"));
        String color = line(app.getProperty("color", "blue")), version = line(app.getProperty("version", "1.0")), wrong = null;
        if (id.isEmpty()) wrong = b.m("name precisa ter letras.", "name needs letters.");
        else if (!ICONS.contains(icon)) wrong = b.m("o ícone \"" + icon + "\" não existe. Escolha um destes: ", "the icon \"" + icon + "\" does not exist. Choose one of these: ") + String.join(", ", ICONS);
        else if (!COLORS.containsKey(color) && !color.matches("#?[0-9A-Fa-f]{6}")) wrong = b.m("a cor \"" + color + "\" não existe. Escolha uma destas: ", "the color \"" + color + "\" does not exist. Choose one of these: ") + String.join(", ", COLORS.keySet());
        else if (!version.matches("[0-9]+(\\.[0-9]+){0,3}")) wrong = b.m("version são números separados por pontos, como 1.0.", "version is numbers separated by dots, such as 1.0.");
        if (wrong != null) return answer(1, b.m("Erro em app.txt: ", "Error in app.txt: ") + wrong + "\n");

        b.compile();
        if (!b.problems.isEmpty()) return answer(1, b.report());
        if (!b.classes.containsKey("Main")) return answer(1, b.m("Main.java precisa ter a classe Main, sem package.\n", "Main.java needs the class Main, without a package.\n"));

        boolean window = b.window();
        ByteArrayOutputStream program = new ByteArrayOutputStream();
        program.write(utf(window ? "#!native javavm\n" : "#!native javavm console\n"));
        program.write(b.code());
        byte[] code = program.toByteArray();
        if (code.length > 4 << 20) return answer(1, b.m("O programa passou de 4 MB.\n", "The program is larger than 4 MB.\n"));
        String out = dir + "/build/";
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        put(o, utf("0"), utf(b.m("Compilado: ", "Compiled: ") + title + " " + version + "\n"));
        put(o, utf(out + "run"), utf("x"), code);
        put(o, utf(out + "id"), utf("-"), utf("app-" + id + "\n"));
        put(o, utf(out + "package/manifest"), utf("-"), utf("name=app-" + id + "\nversion=" + version + "\ntitle=" + title + "\nauthor=" + user + "\ndescription=" + line(app.getProperty("about", title))
                + "\npermissions=" + String.join(",", b.permissions(app.getProperty("permissions", ""))) + "\n"));
        put(o, utf(out + "package/root/usr/" + (window ? "lib/apps/" + id + ".run" : "bin/" + id)), utf("x"), code);
        if (window) put(o, utf(out + "package/root/usr/share/applications/" + id + ".app"), utf("-"), utf("name=" + title + "\nicon=" + icon + "\ncolor="
                + COLORS.getOrDefault(color, color.replace("#", "")) + "\ntype=program\norder=50\n"));
        return o.toByteArray();
    }
}
