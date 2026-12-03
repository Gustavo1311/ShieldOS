import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.text.Normalizer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;

/**
 * Shield Compiler: turns a .shield file into an app for Shield OS.
 *
 * Every problem is reported with its place, what it means and how to solve it, in the language of
 * the system. The result is a tree of instructions that userland/appvm.cpp runs.
 */
public final class Main {
    /** Same order as the Op enum in appvm.cpp. Only add at the end. */
    private static final List<String> OPS = Arrays.asList(("NUM STR TRUE FALSE NOTHING GLOBAL LOCAL LIST INDEX ADD SUB MUL DIV MOD EQ NE LT GT LE GE "
            + "AND OR NOT NEG JOIN CALL BUILTIN SET IF WHILE REPEAT EACH RANGE RETURN STOP SKIP EVAL PUSH DROP OPEN BACK BLOCK "
            + "TEXT TITLE BUTTON INPUT SWITCH ITEM ROW SPACE PROGRESS").split(" "));
    /** name, fewest and most arguments, permission, "!" when it does something. Same order as Fn in appvm.cpp. */
    private static final String[] FUNCTIONS = ("length:1:1 upper:1:1 lower:1:1 trim:1:1 contains:2:2 replace:3:3 split:2:2 join:2:2 number:1:1 round:1:2 floor:1:1 "
            + "abs:1:1 random:2:2 time:0:0 date:0:0 seconds:0:0 message:1:1::! vibrate:0:1:vibrator:! location:0:0:location:! fetch:1:1:net:! battery:0:0 sort:1:1 "
            + "part:3:3 position:2:2 sqrt:1:1").split(" ");
    private static final List<String> ICONS = Arrays.asList(("activity archive battery calculator camera check copy download edit file flash folder grid home info language "
            + "location lock media mic moon music net package palette play plus power repeat restart save search sensors settings shield shuffle speed sun terminal text "
            + "timer trash user users vibrator video").split(" "));
    private static final Map<String, String> COLORS = new LinkedHashMap<>();
    private static final Set<String> TOP = words("app icon color version about var saved screen function start every");
    private static final Set<String> ELEMENTS = words("text title button input switch item row space progress");
    private static final Set<String> ACTIONS = words("if while repeat for return stop skip add remove open back");
    private static final Set<String> OTHER = words("end else and or not true false nothing in at to from times");
    private static final Set<String> RESERVED = new HashSet<>();

    static {
        String[] c = {"blue", "3584E4", "teal", "2190A4", "green", "3A944A", "yellow", "C88800", "orange", "ED5B00", "red", "E62D42", "pink", "D56199", "purple", "9141AC", "gray", "6F8396"};
        for (int i = 0; i < c.length; i += 2) COLORS.put(c[i], c[i + 1]);
        for (Set<String> s : Arrays.asList(TOP, ELEMENTS, ACTIONS, OTHER)) RESERVED.addAll(s);
    }

    private static Set<String> words(String s) { return new LinkedHashSet<>(Arrays.asList(s.split(" "))); }

    // ---------- problems ----------

    /** A problem found in the code. */
    private static final class Problem {
        int line, col, len;
        String what, means, fix;
    }

    /** Stops reading the current line. */
    private static final class Bad extends RuntimeException {
        Bad() { super(null, null, false, false); }
    }

    private final boolean en;
    private final String file;
    private final String[] lines;
    private final TreeMap<Integer, Problem> problems = new TreeMap<>();  // one per line: the others usually come from it

    private Main(boolean english, String file, String source) {
        en = english;
        this.file = file;
        lines = source.replace("\r\n", "\n").replace('\r', '\n').replace("\t", "    ").split("\n", -1);
    }

    private String m(String pt, String english) { return en ? english : pt; }

    private Bad problem(Token t, String what, String means, String fix) {
        Problem p = new Problem();
        p.line = t.line;
        p.col = t.col;
        p.len = Math.max(1, t.len);
        p.what = what;
        p.means = means;
        p.fix = fix;
        problems.putIfAbsent(p.line, p);
        return new Bad();
    }

    private String report() {
        StringBuilder b = new StringBuilder();
        int shown = 0;
        for (Problem p : problems.values()) {
            if (++shown > 20) break;
            String src = lines[p.line - 1], num = String.valueOf(p.line);
            b.append("\033[1;31m").append(m("Erro em ", "Error in ")).append(file).append(m(", linha ", ", line ")).append(p.line).append(m(", coluna ", ", column ")).append(p.col).append("\033[0m\n\n");
            b.append("  \033[90m").append(num).append(" |\033[0m ").append(src).append("\n  ").append(spaces(num.length())).append(" \033[90m|\033[0m ").append(spaces(p.col - 1)).append("\033[1;31m");
            for (int i = 0; i < Math.min(p.len, Math.max(1, src.length() - p.col + 1)); i++) b.append('^');
            b.append("\033[0m\n\n\033[1m").append(p.what).append("\033[0m\n");
            b.append("\033[33m").append(m("Significado: ", "Meaning: ")).append("\033[0m").append(p.means).append("\n");
            b.append("\033[32m").append(m("Como resolver: ", "How to fix: ")).append("\033[0m").append(p.fix).append("\n\n");
        }
        int n = problems.size();
        b.append(n == 1 ? m("1 erro encontrado.", "1 error found.") : m(n + " erros encontrados.", n + " errors found.")).append("\n");
        return b.toString();
    }

    private static String spaces(int n) {
        char[] c = new char[Math.max(0, n)];
        Arrays.fill(c, ' ');
        return new String(c);
    }

    /** Closest known word, for typing mistakes. */
    private static String similar(String w, Iterable<String> known) {
        String best = null;
        int least = w.length() < 4 ? 2 : 3;
        for (String k : known) {
            int d = distance(w.toLowerCase(), k.toLowerCase());
            if (d < least && d < k.length()) {
                least = d;
                best = k;
            }
        }
        return best;
    }

    private static int distance(String a, String b) {
        int[][] d = new int[a.length() + 1][b.length() + 1];
        for (int i = 0; i <= a.length(); i++)
            for (int j = 0; j <= b.length(); j++) {
                if (i == 0 || j == 0) d[i][j] = i + j;
                else {
                    d[i][j] = Math.min(Math.min(d[i - 1][j], d[i][j - 1]) + 1, d[i - 1][j - 1] + (a.charAt(i - 1) == b.charAt(j - 1) ? 0 : 1));
                    if (i > 1 && j > 1 && a.charAt(i - 1) == b.charAt(j - 2) && a.charAt(i - 2) == b.charAt(j - 1)) d[i][j] = Math.min(d[i][j], d[i - 2][j - 2] + 1);
                }
            }
        return d[a.length()][b.length()];
    }

    private String didYouMean(String w, Iterable<String> known, String otherwise) {
        String s = similar(w, known);
        return s == null ? otherwise : m("você quis dizer \"" + s + "\"? Se não, " + otherwise, "did you mean \"" + s + "\"? If not, " + otherwise);
    }

    // ---------- words ----------

    private static final int WORD = 1, NUMBER = 2, TEXT = 3, SIGN = 4, END = 5;

    private static final class Token {
        int kind, line, col, len;
        String s;

        Token(int kind, String s, int line, int col, int len) {
            this.kind = kind;
            this.s = s;
            this.line = line;
            this.col = col;
            this.len = len;
        }

        boolean is(String x) { return (kind == WORD || kind == SIGN) && s.equals(x); }
    }

    private static boolean letter(char c) { return Character.isLetter(c) || c == '_'; }

    /** Splits part of a line; texts keep their raw content, with the column where it starts. */
    private List<Token> read(String src, int line, int from, int to) {
        List<Token> out = new ArrayList<>();
        int i = from;
        while (i < to) {
            char c = src.charAt(i);
            int s = i;
            if (c == ' ' || c == ' ') i++;
            else if (c == '#' || src.startsWith("//", i)) break;
            else if (letter(c)) {
                while (i < to && (letter(src.charAt(i)) || Character.isDigit(src.charAt(i)))) i++;
                out.add(new Token(WORD, src.substring(s, i), line, s + 1, i - s));
            } else if (c >= '0' && c <= '9') {
                while (i < to && (Character.isLetterOrDigit(src.charAt(i)) || src.charAt(i) == '.' || (src.charAt(i) == ',' && i + 1 < to && Character.isDigit(src.charAt(i + 1)) && out.isEmpty()))) i++;
                String n = src.substring(s, i);
                Token t = new Token(NUMBER, n, line, s + 1, i - s);
                if (!n.matches("[0-9]+(\\.[0-9]+)?")) throw problem(t, m("\"" + n + "\" não é um número válido.", "\"" + n + "\" is not a valid number."),
                        m("um número só tem dígitos e, se for quebrado, um ponto.", "a number only has digits and, when it is not whole, one dot."),
                        m("escreva, por exemplo, 10 ou 2.5. Nomes não podem começar com número.", "write, for example, 10 or 2.5. Names cannot start with a digit."));
                out.add(t);
            } else if (c == '"' || c == '“' || c == '”') {
                if (c != '"') throw problem(new Token(SIGN, "", line, s + 1, 1), m("Estas aspas são do tipo errado.", "These are the wrong kind of quotes."),
                        m("o código usa aspas retas, e estas são as curvas dos editores de texto.", "code uses straight quotes, and these are the curly ones from word processors."), m("troque por \"", "replace them with \""));
                i++;
                while (i < to && src.charAt(i) != '"') i += src.charAt(i) == '\\' ? 2 : 1;
                if (i >= to) throw problem(new Token(TEXT, "", line, s + 1, to - s), m("Este texto não foi fechado.", "This text was never closed."),
                        m("todo texto começa e termina com aspas, na mesma linha.", "every text starts and ends with quotes, on the same line."), m("coloque \" no fim do texto.", "put \" at the end of the text."));
                i++;
                out.add(new Token(TEXT, src.substring(s + 1, i - 1), line, s + 1, i - s));
            } else {
                String two = i + 1 < to ? src.substring(i, i + 2) : "";
                String sign = Arrays.asList("==", "!=", "<=", ">=", "&&", "||").contains(two) ? two : String.valueOf(c);
                i += sign.length();
                Token t = new Token(SIGN, sign, line, s + 1, sign.length());
                if (sign.equals("&&") || sign.equals("||") || sign.equals("!")) {
                    String w = sign.equals("&&") ? "and" : sign.equals("||") ? "or" : "not";
                    throw problem(t, m("\"" + sign + "\" não existe nesta linguagem.", "\"" + sign + "\" does not exist in this language."), m("aqui se usa uma palavra no lugar desse sinal.", "a word is used here instead of this sign."), m("troque por: ", "replace it with: ") + w);
                }
                if (!Arrays.asList("==", "!=", "<=", ">=").contains(sign) && "+-*/%=<>()[],:".indexOf(c) < 0)
                    throw problem(t, m("O sinal \"" + c + "\" não faz parte da linguagem.", "The sign \"" + c + "\" is not part of the language."), m("o compilador não sabe o que fazer com ele.", "the compiler does not know what to do with it."),
                            m("apague o sinal ou, se ele faz parte de um texto, coloque o texto entre aspas.", "delete it or, if it belongs to a text, put the text between quotes."));
                out.add(t);
            }
        }
        out.add(new Token(END, "", line, Math.min(i, to) + 1, 1));
        return out;
    }

    // ---------- tree ----------

    private static final class Node {
        final String op;
        final Token at;
        int a;
        String name;
        final List<Node> kids = new ArrayList<>();

        Node(String op, Token at, Node... k) {
            this.op = op;
            this.at = at;
            kids.addAll(Arrays.asList(k));
        }
    }

    private static final class Body {
        Token name, title;
        String every = "0";
        List<Token> params = new ArrayList<>();
        Node code;
        int locals;
    }

    private static final class Global {
        Token name;
        boolean saved;
        Node init;
    }

    private List<Token> row;
    private int pos, lineNo, depth;
    private final List<Global> globals = new ArrayList<>();
    private final List<Body> functions = new ArrayList<>(), screens = new ArrayList<>(), timers = new ArrayList<>(), starts = new ArrayList<>();
    private final Map<String, String> info = new HashMap<>();
    private Token suspect;  // block whose "end" seems to be missing, judging by the spaces at the left

    private Token peek() { return row.get(pos); }

    private Token next() { return row.get(Math.min(pos++, row.size() - 1)); }

    private boolean accept(String s) {
        if (!peek().is(s)) return false;
        pos++;
        return true;
    }

    private void finish() {
        Token t = peek();
        if (t.kind == END) return;
        if (t.is("=")) throw problem(t, m("\"=\" não serve para comparar.", "\"=\" is not for comparing."), m("um \"=\" guarda um valor; para perguntar se dois valores são iguais são dois.", "one \"=\" stores a value; asking whether two values are equal takes two."), m("troque por ==", "replace it with =="));
        throw problem(t, m("\"" + raw(t) + "\" está sobrando aqui.", "\"" + raw(t) + "\" does not belong here."), m("o comando já tinha terminado antes deste ponto.", "the command had already ended before this point."),
                t.kind == SIGN ? m("apague o que sobrou.", "delete what is left over.") : m("coloque na linha de baixo, ou junte os valores com + ou vírgula.", "move it to the next line, or join the values with + or a comma."));
    }

    private String raw(Token t) { return lines[t.line - 1].substring(t.col - 1, Math.min(lines[t.line - 1].length(), t.col - 1 + t.len)); }

    private Token name(String whatPt, String whatEn) {
        Token t = next();
        if (t.kind != WORD) throw problem(t, m("Falta o nome " + whatPt + ".", "The name of the " + whatEn + " is missing."), m("é por ele que o resto do código vai chamar isto.", "the rest of the code uses it to refer to this."), m("escreva um nome, como total ou minhaLista.", "write a name, such as total or myList."));
        if (RESERVED.contains(t.s) || function(t.s) >= 0)
            throw problem(t, m("\"" + t.s + "\" já é uma palavra da linguagem.", "\"" + t.s + "\" is already a word of the language."), m("ela tem um significado próprio e não pode ser usada como nome.", "it has its own meaning and cannot be used as a name."),
                    m("escolha outro nome, como ", "choose another name, such as ") + m("meu", "my") + Character.toUpperCase(t.s.charAt(0)) + t.s.substring(1));
        return t;
    }

    private static int function(String n) {
        for (int i = 0; i < FUNCTIONS.length; i++) if (FUNCTIONS[i].startsWith(n + ":")) return i;
        return -1;
    }

    // ----- lines -----

    /** Moves to the next line with something in it; false at the end of the file. */
    private boolean advance() {
        while (lineNo < lines.length) {
            lineNo++;
            try {
                row = read(lines[lineNo - 1], lineNo, 0, lines[lineNo - 1].length());
            } catch (Bad e) {
                // keeps the block structure right even when the line has a problem
                String w = lines[lineNo - 1].trim().split("[^\\p{L}]", 2)[0];
                if (!opens(w)) continue;
                row = new ArrayList<>(Arrays.asList(new Token(WORD, w, lineNo, lines[lineNo - 1].indexOf(w) + 1, w.length()), new Token(END, "", lineNo, lines[lineNo - 1].length() + 1, 1)));
            }
            pos = 0;
            if (peek().kind != END) return true;
        }
        return false;
    }

    private static boolean opens(String w) { return Arrays.asList("screen", "function", "start", "every", "if", "while", "repeat", "for", "button", "row").contains(w); }

    private void parse() {
        while (advance()) {
            Token t = peek();
            try {
                top(t);
            } catch (Bad e) {
                if (t.kind == WORD && Arrays.asList("screen", "function", "start", "every").contains(t.s) && row != null && lineNo == t.line) block(t, false);
            }
        }
    }

    private Token string(String what) {
        Token t = next();
        if (t.kind != TEXT) throw problem(t, m("Falta um texto entre aspas depois de \"" + what + "\".", "A text between quotes is missing after \"" + what + "\"."), m("esta parte do aplicativo é um texto.", "this part of the app is a text."), m("escreva, por exemplo: ", "write, for example: ") + example(what));
        return t;
    }

    private static String example(String what) {
        switch (what) {
            case "icon": return "icon \"calculator\"";
            case "color": return "color \"blue\"";
            case "version": return "version \"1.0\"";
            case "screen": return "screen details \"Details\"";
            default: return what + " \"My app\"";
        }
    }

    private void top(Token t) {
        next();
        if (t.kind != WORD) throw problem(t, m("Uma linha não pode começar com \"" + raw(t) + "\".", "A line cannot start with \"" + raw(t) + "\"."), m("cada linha começa com uma palavra que diz o que fazer.", "each line starts with a word that says what to do."), m("comece com uma palavra como var, screen ou function.", "start with a word such as var, screen or function."));
        switch (t.s) {
            case "app": case "icon": case "color": case "version": case "about": {
                Token v = string(t.s);
                finish();
                if (info.put(t.s, v.s) != null) throw problem(t, m("\"" + t.s + "\" aparece duas vezes.", "\"" + t.s + "\" appears twice."), m("o aplicativo só tem um valor para isto.", "the app has only one value for this."), m("apague uma das duas linhas.", "delete one of the two lines."));
                if (t.s.equals("icon") && !ICONS.contains(v.s)) throw problem(v, m("O ícone \"" + v.s + "\" não existe.", "The icon \"" + v.s + "\" does not exist."), m("o sistema tem uma lista fixa de ícones.", "the system has a fixed list of icons."), didYouMean(v.s, ICONS, m("escolha um destes: ", "choose one of these: ") + String.join(", ", ICONS)));
                if (t.s.equals("color") && !COLORS.containsKey(v.s) && !v.s.matches("#?[0-9A-Fa-f]{6}")) throw problem(v, m("A cor \"" + v.s + "\" não existe.", "The color \"" + v.s + "\" does not exist."), m("a cor é um nome conhecido ou um código como #3584E4.", "a color is a known name or a code such as #3584E4."), didYouMean(v.s, COLORS.keySet(), m("escolha uma destas: ", "choose one of these: ") + String.join(", ", COLORS.keySet())));
                if (t.s.equals("version") && !v.s.matches("[0-9]+(\\.[0-9]+){0,3}")) throw problem(v, m("\"" + v.s + "\" não é uma versão válida.", "\"" + v.s + "\" is not a valid version."), m("a versão são números separados por pontos.", "a version is numbers separated by dots."), m("escreva, por exemplo: ", "write, for example: ") + "version \"1.0\"");
                if (t.s.equals("app") && slug(v.s).isEmpty()) throw problem(v, m("O nome do aplicativo precisa ter letras.", "The name of the app needs letters."), m("o sistema usa o nome para guardar o aplicativo.", "the system uses the name to store the app."), m("escreva, por exemplo: ", "write, for example: ") + "app \"Counter\"");
                return;
            }
            case "saved": case "var": {
                Global g = new Global();
                if (t.s.equals("saved") && !accept("var")) throw problem(peek(), m("Falta \"var\" depois de \"saved\".", "\"var\" is missing after \"saved\"."), m("\"saved var\" cria um valor que continua guardado depois de fechar o aplicativo.", "\"saved var\" creates a value that is kept after the app is closed."), m("escreva, por exemplo: saved var total = 0", "write, for example: saved var total = 0"));
                g.saved = t.s.equals("saved");
                g.name = name("da variável", "variable");
                assign();
                globals.add(g);  // before the value, so a mistake there does not cause others
                g.init = new Node("NOTHING", t);
                g.init = expression();
                finish();
                return;
            }
            case "screen": {
                Body b = new Body();
                screens.add(b);
                if (peek().kind == WORD) b.name = name("da tela", "screen");
                if (peek().kind != END) b.title = string("screen");
                finish();
                b.code = block(t, true);
                return;
            }
            case "function": {
                Body b = new Body();
                functions.add(b);
                b.name = new Token(WORD, "", t.line, t.col, t.len);
                b.name = name("da função", "function");
                expect("(", m("Depois do nome da função vêm parênteses.", "Parentheses come after the name of the function."), "function double(x)");
                while (!accept(")")) {
                    b.params.add(name("do valor que a função recebe", "value the function receives"));
                    if (!peek().is(")")) expect(",", m("Falta uma vírgula ou fechar o parêntese.", "A comma or the closing parenthesis is missing."), "function area(width, height)");
                }
                finish();
                b.code = block(t, false);
                return;
            }
            case "start": case "every": {
                Body b = new Body();
                (t.s.equals("start") ? starts : timers).add(b);
                if (t.s.equals("every")) {
                    Token n = next();
                    if (n.kind != NUMBER) throw problem(n, m("Falta dizer de quantos em quantos segundos.", "How many seconds between each time is missing."), m("\"every\" repete as ações com um intervalo fixo.", "\"every\" repeats the actions at a fixed interval."), m("escreva, por exemplo: ", "write, for example: ") + "every 1");
                    b.every = n.s;
                }
                finish();
                b.code = block(t, false);
                return;
            }
            case "end": throw problem(t, m("Este \"end\" está sobrando.", "This \"end\" is one too many."), m("não há nenhum bloco aberto para ele fechar.", "there is no open block for it to close."), m("apague esta linha, ou veja se um \"end\" acima fechou o bloco cedo demais.", "delete this line, or check whether an \"end\" above closed the block too early."));
        }
        if (ELEMENTS.contains(t.s)) throw outside(t);
        if (ACTIONS.contains(t.s) || peek().is("=") || peek().is("(") || peek().is("["))
            throw problem(t, m("Esta ação está fora de um bloco.", "This action is outside any block."), m("o aplicativo precisa saber quando fazer isto.", "the app needs to know when to do this."),
                    peek().is("=") ? m("para criar a variável, escreva: var " + t.s + " = ...  Para mudar o valor, coloque dentro de um botão, de uma função ou de start.", "to create the variable, write: var " + t.s + " = ...  To change its value, put it inside a button, a function or start.")
                            : m("coloque dentro de um botão, de uma função ou de start ... end.", "put it inside a button, a function or start ... end."));
        throw unknown(t, TOP);
    }

    private Bad outside(Token t) {
        return problem(t, m("\"" + t.s + "\" só pode ficar dentro de uma tela.", "\"" + t.s + "\" can only be inside a screen."), m("ele desenha algo, e só as telas desenham.", "it draws something, and only screens draw."), m("coloque entre \"screen\" e o \"end\" dela.", "put it between \"screen\" and its \"end\"."));
    }

    /** Words from other languages, and what to use here. */
    private static String foreign(String w) {
        Map<String, String> others = new HashMap<>();
        String[] k = {"print", "text", "echo", "text", "label", "text", "def", "function", "func", "function", "let", "var", "const", "var", "elif", "else if", "elseif", "else if", "break", "stop", "continue", "skip", "foreach", "for",
                "se", "if", "enquanto", "while", "fim", "end", "tela", "screen", "botao", "button", "botão", "button", "texto", "text", "variavel", "var", "variável", "var", "funcao", "function", "função", "function", "senao", "else", "senão", "else", "para", "for", "toast", "message", "alert", "message"};
        for (int i = 0; i < k.length; i += 2) others.put(k[i], k[i + 1]);
        return others.get(w.toLowerCase());
    }

    private Bad unknown(Token t, Set<String> known) {
        String hint = foreign(t.s);
        String means = m("o compilador não conhece essa palavra no começo de uma linha.", "the compiler does not know this word at the start of a line.");
        if (hint != null) return problem(t, m("\"" + t.s + "\" não existe nesta linguagem.", "\"" + t.s + "\" does not exist in this language."), means, m("use: ", "use: ") + hint);
        return problem(t, m("\"" + t.s + "\" não é um comando.", "\"" + t.s + "\" is not a command."), means, didYouMean(t.s, known, m("use um destes: ", "use one of these: ") + String.join(", ", known)));
    }

    private void expect(String s, String what, String example) {
        if (accept(s)) return;
        Token t = peek();
        throw problem(t, what, m("falta \"" + s + "\" neste ponto.", "\"" + s + "\" is missing at this point."), m("escreva, por exemplo: ", "write, for example: ") + example);
    }

    private void assign() {
        if (accept("=")) return;
        throw problem(peek(), m("Falta dizer o valor da variável.", "The value of the variable is missing."), m("toda variável começa com algum valor.", "every variable starts with some value."), m("escreva, por exemplo: ", "write, for example: ") + "var total = 0");
    }

    private static int indent(String l) { return l.length() - l.replaceAll("^\\s+", "").length(); }

    /** Reads lines until the "end" of the block opened by t. draws: the block belongs to a screen. */
    private Node block(Token t, boolean draws) {
        Node b = new Node("BLOCK", t);
        if (++depth > 60) {
            depth--;
            throw problem(t, m("Há blocos demais um dentro do outro.", "There are too many blocks inside each other."), m("o limite são 60.", "the limit is 60."), m("passe uma parte para uma função.", "move part of it to a function."));
        }
        try {
            while (advance()) {
                Token f = peek();
                if (f.is("end")) {
                    next();
                    if (indent(lines[f.line - 1]) != indent(lines[t.line - 1]) && suspect == null && indent(lines[f.line - 1]) < indent(lines[t.line - 1])) suspect = t;
                    try {
                        finish();
                    } catch (Bad ignored) {
                        // already reported
                    }
                    return b;
                }
                if (f.is("else")) {
                    if (t.is("if") || t.is("else")) return b;
                    problem(f, m("Este \"else\" não tem um \"if\".", "This \"else\" has no \"if\"."), m("\"else\" diz o que fazer quando a condição de um \"if\" é falsa.", "\"else\" says what to do when the condition of an \"if\" is false."), m("veja se um \"end\" acima fechou o \"if\" cedo demais.", "check whether an \"end\" above closed the \"if\" too early."));
                    continue;
                }
                if (f.kind == WORD && (Arrays.asList("screen", "function", "start", "every").contains(f.s)) && !row.get(1).is("=")) {
                    lineNo--;  // the next block starts here, so this one was never closed
                    unclosed(t);
                    return b;
                }
                try {
                    Node s = statement(f, draws);
                    if (s != null) b.kids.add(s);
                } catch (Bad e) {
                    // the line has a problem, but its block still has to be read
                    if (f.kind == WORD && opens(f.s) && lineNo == f.line) skipBlock(f, draws);
                }
            }
            unclosed(t);
            return b;
        } finally {
            depth--;
        }
    }

    private void skipBlock(Token f, boolean draws) {
        Node b = block(f, draws && !f.s.equals("button"));
        while (f.s.equals("if") && b != null && row != null && pos < row.size() && peek().is("else")) {
            Token e = next();
            b = block(e, draws);
        }
    }

    private void unclosed(Token t) {
        Token w = suspect != null ? suspect : t;
        problem(w, m("Falta um \"end\" para fechar este \"" + w.s + "\".", "An \"end\" is missing to close this \"" + w.s + "\"."), m("todo bloco termina com a palavra end.", "every block finishes with the word end."), m("escreva \"end\" em uma linha própria, depois da última linha do bloco.", "write \"end\" on its own line, after the last line of the block."));
    }

    private Node statement(Token t, boolean draws) {
        next();
        if (t.kind != WORD) throw problem(t, m("Uma linha não pode começar com \"" + raw(t) + "\".", "A line cannot start with \"" + raw(t) + "\"."), m("cada linha começa com uma palavra que diz o que fazer.", "each line starts with a word that says what to do."), m("se for um texto para mostrar, escreva: ", "if it is a text to show, write: ") + "text " + (t.kind == TEXT ? raw(t) : "\"...\""));
        if (ELEMENTS.contains(t.s) && !draws) throw outside(t);
        Node n;
        switch (t.s) {
            case "var": {
                n = new Node("VAR", t);
                Token v = name("da variável", "variable");
                assign();
                n.kids.add(new Node("NAME", v));
                n.kids.add(expression());
                finish();
                return n;
            }
            case "if": {
                n = new Node("IF", t, condition());
                finish();
                n.kids.add(block(t, draws));
                if (closedByElse()) {
                    Token e = next();
                    if (peek().is("if")) n.kids.add(new Node("BLOCK", e, statement(peek(), draws)));
                    else {
                        finish();
                        n.kids.add(block(e, draws));
                        if (closedByElse()) throw problem(peek(), m("Este \"if\" já tinha um \"else\".", "This \"if\" already had an \"else\"."), m("só pode haver um \"else\" no fim.", "there can be only one \"else\" at the end."), m("use \"else if\" com uma condição nos casos do meio.", "use \"else if\" with a condition for the cases in between."));
                    }
                }
                return n;
            }
            case "while": case "repeat":
                n = new Node(t.s.toUpperCase(), t, t.s.equals("while") ? condition() : expression());
                if (t.s.equals("repeat")) accept("times");
                finish();
                n.kids.add(block(t, draws));
                return n;
            case "for": {
                Token v = name("de cada item", "each item");
                Node var = new Node("NAME", v), at = null;
                if (accept("from")) {
                    n = new Node("RANGE", t, var, expression());
                    expect("to", m("Falta dizer até onde contar.", "Where to stop counting is missing."), "for i from 1 to 10");
                    n.kids.add(expression());
                } else {
                    if (accept("at")) at = new Node("NAME", name("da posição", "position"));
                    expect("in", m("Falta dizer qual lista percorrer.", "Which list to go through is missing."), "for task in tasks");
                    n = new Node("EACH", t, var, expression());
                }
                finish();
                n.kids.add(block(t, draws));
                if (at != null) n.kids.add(at);
                return n;
            }
            case "return":
                n = new Node("RETURN", t);
                if (peek().kind != END) n.kids.add(expression());
                finish();
                return n;
            case "stop": case "skip": case "back":
                finish();
                return new Node(t.s.toUpperCase(), t);
            case "add": case "remove": {
                boolean add = t.s.equals("add");
                n = new Node(add ? "PUSH" : "DROP", t, expression());
                expect(add ? "to" : "from", add ? m("Falta dizer em qual lista colocar.", "Which list to put it in is missing.") : m("Falta dizer de qual lista tirar.", "Which list to take it from is missing."), add ? "add \"milk\" to tasks" : "remove 1 from tasks");
                n.kids.add(target());
                finish();
                return n;
            }
            case "open":
                n = new Node("OPEN", t);
                n.kids.add(new Node("NAME", name("da tela", "screen")));
                finish();
                return n;
            case "text": case "title": case "progress":
                n = new Node(t.s.toUpperCase(), t, expression());
                finish();
                return n;
            case "space":
                finish();
                return new Node("SPACE", t);
            case "row":
                finish();
                return new Node("ROW", t, block(t, true));
            case "input": case "switch": {
                Node v = target();
                if (peek().kind == END) throw problem(peek(), m("Falta o texto que explica este campo.", "The text that explains this field is missing."), m("quem usa o aplicativo precisa saber o que colocar ali.", "whoever uses the app needs to know what goes there."), m("escreva, por exemplo: ", "write, for example: ") + (t.s.equals("input") ? "input name \"Your name\"" : "switch loud \"Sound\""));
                n = new Node(t.s.toUpperCase(), t, v, expression());
                finish();
                return n;
            }
            case "button": case "item": {
                n = new Node(t.s.toUpperCase(), t, expression());
                boolean plain = t.s.equals("item") && accept(":") == false && !deeper();
                finish();
                if (!plain) n.kids.add(block(t, false));
                return n;
            }
            case "app": case "icon": case "color": case "version": case "about": case "saved":
                throw problem(t, m("\"" + t.s + "\" não pode ficar dentro de um bloco.", "\"" + t.s + "\" cannot be inside a block."), m("ele vale para o aplicativo inteiro.", "it applies to the whole app."), m("coloque no começo do arquivo.", "put it at the beginning of the file."));
        }
        if (peek().is("=") || peek().is("[")) {
            pos--;
            if (OTHER.contains(t.s) || ACTIONS.contains(t.s)) name("da variável", "variable");
            Node v = target();
            if (!accept("=")) throw problem(peek(), m("Esta linha não faz nada.", "This line does nothing."), m("ela mostra um valor, mas não diz o que fazer com ele.", "it names a value but does not say what to do with it."), m("para mudar o valor, use = depois dele.", "to change the value, use = after it."));
            n = new Node("SET", t, v, expression());
            finish();
            return n;
        }
        if (peek().is("(")) {
            pos--;
            n = new Node("EVAL", t, expression());
            finish();
            return n;
        }
        if (peek().is("+") || peek().is("-")) throw problem(peek(), m("Esta linha não guarda o resultado.", "This line does not store the result."), m("a conta é feita, mas o valor se perde.", "the math is done, but the value is lost."), m("escreva, por exemplo: ", "write, for example: ") + t.s + " = " + t.s + " " + peek().s + " 1");
        Set<String> all = new LinkedHashSet<>(ACTIONS);
        all.add("var");
        if (draws) all.addAll(ELEMENTS);
        if (peek().kind == END && isGlobal(t.s)) throw problem(t, m("Esta linha não faz nada.", "This line does nothing."), m("ela mostra um valor, mas não diz o que fazer com ele.", "it names a value but does not say what to do with it."), draws ? m("para mostrar na tela, escreva: text ", "to show it on the screen, write: text ") + t.s : m("para mudar o valor, escreva: ", "to change the value, write: ") + t.s + " = ...");
        throw unknown(t, all);
    }

    private boolean isGlobal(String n) {
        for (Global g : globals) if (g.name.s.equals(n)) return true;
        return false;
    }

    /** An "item" only has a block when the next line is further to the right. */
    private boolean deeper() {
        for (int i = lineNo; i < lines.length; i++) {
            String l = lines[i].trim();
            if (l.isEmpty() || l.startsWith("#") || l.startsWith("//")) continue;
            return indent(lines[i]) > indent(lines[lineNo - 1]);
        }
        return false;
    }

    private boolean closedByElse() { return row != null && pos < row.size() && peek().is("else"); }

    /** Something that can receive a value: a variable or an item of a list. */
    private Node target() {
        Node n = new Node("NAME", name("da variável", "variable"));
        while (peek().is("[")) n = index(n);
        return n;
    }

    private Node index(Node of) {
        Token t = next();
        Node n = new Node("INDEX", t, of, expression());
        expect("]", m("Falta fechar o colchete.", "The square bracket was not closed."), "tasks[1]");
        return n;
    }

    // ----- values -----

    private Node condition() {
        Node n = expression();
        finish();
        return n;
    }

    private int level;

    private Node expression() {
        if (++level > 60) {
            level = 0;
            throw problem(peek(), m("Esta conta é longa demais.", "This expression is too long."), m("há parênteses demais um dentro do outro.", "there are too many parentheses inside each other."), m("guarde uma parte em uma variável antes.", "store part of it in a variable first."));
        }
        try {
            return binary(0);
        } finally {
            level = Math.max(0, level - 1);
        }
    }

    private static final String[][] LEVELS = {{"or"}, {"and"}, {"==", "!=", "<", ">", "<=", ">="}, {"+", "-"}, {"*", "/", "%"}};
    private static final Map<String, String> SIGNS = new HashMap<>();

    static {
        String[] s = {"or", "OR", "and", "AND", "==", "EQ", "!=", "NE", "<", "LT", ">", "GT", "<=", "LE", ">=", "GE", "+", "ADD", "-", "SUB", "*", "MUL", "/", "DIV", "%", "MOD"};
        for (int i = 0; i < s.length; i += 2) SIGNS.put(s[i], s[i + 1]);
    }

    private Node binary(int l) {
        if (l == 2 && peek().is("not")) return new Node("NOT", next(), binary(2));
        if (l == LEVELS.length) return unary();
        Node a = binary(l + 1);
        int parts = 0;
        while ((peek().kind == SIGN || peek().kind == WORD) && Arrays.asList(LEVELS[l]).contains(peek().s)) {
            Token t = next();
            if (++parts > 200) throw problem(t, m("Esta conta é longa demais.", "This expression is too long."), m("o limite são 200 partes.", "the limit is 200 parts."), m("guarde uma parte em uma variável antes.", "store part of it in a variable first."));
            a = new Node(SIGNS.get(t.s), t, a, binary(l + 1));
        }
        return a;
    }

    private Node unary() {
        if (peek().is("-")) {
            Token t = next();
            if (++level > 60) throw problem(t, m("Há sinais demais aqui.", "There are too many signs here."), m("um só já basta.", "one is enough."), m("apague os que sobram.", "delete the extra ones."));
            return new Node("NEG", t, unary());
        }
        Node n = value();
        while (peek().is("[")) n = index(n);
        return n;
    }

    private Node value() {
        Token t = next();
        if (t.kind == NUMBER) return constant("NUM", t, t.s);
        if (t.kind == TEXT) return text(t);
        if (t.is("(")) {
            Node n = expression();
            expect(")", m("Falta fechar o parêntese.", "The parenthesis was not closed."), "(a + b) * 2");
            return n;
        }
        if (t.is("[")) {
            Node n = new Node("LIST", t);
            while (!accept("]")) {
                n.kids.add(expression());
                if (!peek().is("]")) expect(",", m("Falta uma vírgula ou fechar a lista.", "A comma or the closing bracket is missing."), "[\"a\", \"b\", \"c\"]");
            }
            return n;
        }
        if (t.is("true") || t.is("false") || t.is("nothing")) return new Node(t.s.toUpperCase(), t);
        if (t.kind == WORD && (!RESERVED.contains(t.s) || peek().is("("))) {
            if (!accept("(")) return new Node("NAME", t);
            Node n = new Node("CALL", t);
            while (!accept(")")) {
                n.kids.add(expression());
                if (!peek().is(")")) expect(",", m("Falta uma vírgula ou fechar o parêntese.", "A comma or the closing parenthesis is missing."), t.s + "(a, b)");
            }
            return n;
        }
        if (t.kind == WORD) throw problem(t, m("\"" + t.s + "\" não é um valor.", "\"" + t.s + "\" is not a value."), m("é uma palavra da linguagem, e aqui precisa de um número, um texto ou uma variável.", "it is a word of the language, and a number, a text or a variable is needed here."), m("se for um texto, coloque entre aspas: ", "if it is a text, put it between quotes: ") + "\"" + t.s + "\"");
        if (t.is("=")) throw problem(t, m("Há um \"=\" a mais aqui.", "There is an extra \"=\" here."), m("depois do sinal vem um valor.", "a value comes after the sign."), m("para guardar um valor use = e para comparar use ==", "use = to store a value and == to compare"));
        throw problem(t, t.kind == END ? m("Falta um valor no fim da linha.", "A value is missing at the end of the line.") : m("Falta um valor antes de \"" + raw(t) + "\".", "A value is missing before \"" + raw(t) + "\"."), m("aqui precisa de um número, um texto ou uma variável.", "a number, a text or a variable is needed here."), m("complete com um valor, como 10, \"texto\" ou o nome de uma variável.", "complete it with a value, such as 10, \"text\" or the name of a variable."));
    }

    private Node constant(String op, Token t, String s) {
        Node n = new Node(op, t);
        n.name = s;
        return n;
    }

    /** "Total: {total}" becomes the text followed by the value. */
    private Node text(Token t) {
        String src = lines[t.line - 1];
        Node all = new Node("JOIN", t);
        StringBuilder b = new StringBuilder();
        int end = t.col + t.len - 2;
        for (int i = t.col; i < end; i++) {
            char c = src.charAt(i);
            if (c == '\\' && i + 1 < end) {
                char n = src.charAt(++i);
                if ("n\"\\{}".indexOf(n) < 0) throw problem(new Token(SIGN, "", t.line, i, 2), m("\"\\" + n + "\" não existe.", "\"\\" + n + "\" does not exist."), m("a barra invertida só vem antes de n, aspas, chaves ou outra barra.", "a backslash only comes before n, quotes, braces or another backslash."), m("para mostrar uma barra, escreva \\\\", "to show a backslash, write \\\\"));
                b.append(n == 'n' ? '\n' : n);
            } else if (c == '{') {
                int close = src.indexOf('}', i);
                Token here = new Token(SIGN, "", t.line, i + 1, 1);
                if (close < 0 || close >= end) throw problem(here, m("Falta fechar a chave deste valor.", "The brace of this value was not closed."), m("o que fica entre { e } é trocado pelo valor.", "whatever is between { and } is replaced by its value."), m("escreva, por exemplo: \"Total: {total}\". Para mostrar a chave, escreva \\{", "write, for example: \"Total: {total}\". To show the brace itself, write \\{"));
                if (b.length() > 0) all.kids.add(constant("STR", t, b.toString()));
                b.setLength(0);
                List<Token> row0 = row;
                int pos0 = pos;
                row = read(src, t.line, i + 1, close);
                pos = 0;
                all.kids.add(expression());
                finish();
                row = row0;
                pos = pos0;
                i = close;
            } else b.append(c);
        }
        if (all.kids.isEmpty()) return constant("STR", t, b.toString());
        if (b.length() > 0) all.kids.add(constant("STR", t, b.toString()));
        return all;
    }

    // ---------- meaning ----------

    private final Map<String, Integer> globalAt = new LinkedHashMap<>(), functionAt = new LinkedHashMap<>(), screenAt = new LinkedHashMap<>();
    private final Set<String> permissions = new LinkedHashSet<>();
    private final Map<String, Integer> locals = new LinkedHashMap<>();
    private int slots, loops, known, frozen;  // frozen: variables below this number belong to the screen, not to the button
    private boolean inFunction, drawing, tapping;

    private void declare(Map<String, Integer> where, Token t, int at) {
        for (Map<String, Integer> m : Arrays.asList(globalAt, functionAt, screenAt))
            if (m.containsKey(t.s)) {
                problem(t, m("O nome \"" + t.s + "\" já está em uso.", "The name \"" + t.s + "\" is already taken."), m("duas coisas com o mesmo nome confundiriam o aplicativo.", "two things with the same name would confuse the app."), m("escolha outro nome para uma delas.", "choose another name for one of them."));
                return;
            }
        where.put(t.s, at);
    }

    private void check() {
        for (int i = 0; i < functions.size(); i++) if (!functions.get(i).name.s.isEmpty()) declare(functionAt, functions.get(i).name, i);
        int main = -1;
        for (int i = 0; i < screens.size(); i++) {
            Body s = screens.get(i);
            if (s.name != null) declare(screenAt, s.name, i);
            else if (main < 0) main = i;
            else problem(s.code != null ? s.code.at : end(), m("Já existe uma tela principal.", "There is already a main screen."), m("só uma tela pode ficar sem nome: a que abre primeiro.", "only one screen can have no name: the one that opens first."), m("dê um nome a esta, como: screen details", "name this one, such as: screen details"));
        }
        for (int i = 0; i < globals.size(); i++) {
            known = i;
            try {
                globals.get(i).init = resolve(globals.get(i).init);
            } catch (Bad e) {
                // reported; the variable still exists for the rest of the code
            }
            declare(globalAt, globals.get(i).name, i);
        }
        known = globals.size();
        inFunction = true;
        for (Body b : functions) body(b);
        inFunction = false;
        drawing = true;
        for (Body b : screens) body(b);
        drawing = false;
        for (Body b : timers) body(b);
        for (Body b : starts) body(b);
        if (!info.containsKey("app") && problems.isEmpty()) problem(first(), m("Falta o nome do aplicativo.", "The name of the app is missing."), m("é o nome que aparece no menu.", "it is the name shown in the menu."), m("escreva na primeira linha: ", "write on the first line: ") + "app \"My app\"");
        if (screens.isEmpty() && problems.isEmpty()) problem(end(), m("O aplicativo não tem nenhuma tela.", "The app has no screen."), m("é a tela que mostra textos e botões.", "the screen is what shows texts and buttons."), m("acrescente: screen, e depois text \"Hello\", e depois end, cada um em uma linha.", "add: screen, then text \"Hello\", then end, each on its own line."));
        if (main < 0 && !screens.isEmpty()) main = 0;
        if (main > 0) {  // the main one comes first; "open" follows the names
            Body b = screens.remove(main);
            screens.add(0, b);
        }
    }

    private Token first() { return new Token(END, "", 1, 1, Math.max(1, lines[0].length())); }

    private Token end() {
        int l = lines.length;
        while (l > 1 && lines[l - 1].trim().isEmpty()) l--;
        return new Token(END, "", l, 1, Math.max(1, lines[l - 1].length()));
    }

    private void body(Body b) {
        locals.clear();
        slots = loops = frozen = 0;
        tapping = false;
        for (Token p : b.params) local(p);
        if (b.code != null) b.code = resolve(b.code);
        b.locals = slots;
    }

    private Node local(Token t) {
        if (globalAt.containsKey(t.s) || functionAt.containsKey(t.s) || screenAt.containsKey(t.s) || locals.containsKey(t.s))
            problem(t, m("O nome \"" + t.s + "\" já está em uso.", "The name \"" + t.s + "\" is already taken."), m("duas coisas com o mesmo nome confundiriam o aplicativo.", "two things with the same name would confuse the app."), m("escolha outro nome, ou tire \"var\" se a ideia era mudar o valor que já existe.", "choose another name, or remove \"var\" if you meant to change the existing value."));
        Node n = new Node("LOCAL", t);
        n.a = slots++;
        locals.put(t.s, n.a);
        return n;
    }

    private Node find(Token t) {
        Node n;
        if (locals.containsKey(t.s)) {
            n = new Node("LOCAL", t);
            n.a = locals.get(t.s);
            return n;
        }
        if (globalAt.containsKey(t.s)) {
            n = new Node("GLOBAL", t);
            n.a = globalAt.get(t.s);
            return n;
        }
        if (functionAt.containsKey(t.s) || function(t.s) >= 0) throw problem(t, m("\"" + t.s + "\" é uma função, e faltam os parênteses.", "\"" + t.s + "\" is a function, and its parentheses are missing."), m("os parênteses mandam a função trabalhar.", "the parentheses tell the function to run."), m("escreva: ", "write: ") + t.s + "()");
        for (int i = known; i < globals.size(); i++)
            if (globals.get(i).name.s.equals(t.s)) throw problem(t, m("\"" + t.s + "\" só é criada mais abaixo.", "\"" + t.s + "\" is only created further down."), m("as variáveis são criadas na ordem em que aparecem.", "variables are created in the order they appear."), m("passe a linha que cria \"" + t.s + "\" para cima desta.", "move the line that creates \"" + t.s + "\" above this one."));
        Set<String> all = new LinkedHashSet<>(locals.keySet());
        all.addAll(globalAt.keySet());
        throw problem(t, m("\"" + t.s + "\" não existe.", "\"" + t.s + "\" does not exist."), m("o código usa um nome que ainda não foi criado.", "the code uses a name that was not created yet."),
                didYouMean(t.s, all, m("crie antes com: var " + t.s + " = 0", "create it first with: var " + t.s + " = 0") + m(". Se for um texto, coloque entre aspas.", ". If it is a text, put it between quotes.")));
    }

    /** Where a value is stored: in a screen, only buttons may change things. */
    private Node store(Node n, Token at) {
        Node r = resolve(n), x = r;
        while (x.op.equals("INDEX")) x = x.kids.get(0);
        if (drawing && !tapping && x.op.equals("GLOBAL") && !at.is("input") && !at.is("switch"))
            throw problem(at, m("A tela não pode mudar \"" + x.at.s + "\" enquanto é desenhada.", "The screen cannot change \"" + x.at.s + "\" while it is being drawn."), m("a tela é desenhada de novo toda hora, então o valor mudaria sozinho.", "the screen is drawn again all the time, so the value would change by itself."), m("coloque esta linha dentro de um botão.", "put this line inside a button."));
        if (x.op.equals("LOCAL") && (x.a < frozen || at.is("input") || at.is("switch")))
            throw problem(at.is("input") || at.is("switch") ? x.at : at, m("\"" + x.at.s + "\" é temporária, e a mudança se perderia.", "\"" + x.at.s + "\" is temporary, so the change would be lost."), m("ela é criada de novo cada vez que a tela é desenhada.", "it is created again every time the screen is drawn."), m("crie a variável no começo do arquivo, fora da tela.", "create the variable at the beginning of the file, outside the screen."));
        return r;
    }

    private void effect(Token t) {
        if (drawing && !tapping) throw problem(t, m("\"" + t.s + "\" não pode ficar solta na tela.", "\"" + t.s + "\" cannot be loose on the screen."), m("a tela é desenhada de novo toda hora, e isto aconteceria sem parar.", "the screen is drawn again all the time, so this would never stop happening."), m("coloque dentro de um botão, ou em start ... end para fazer ao abrir.", "put it inside a button, or in start ... end to do it when the app opens."));
    }

    private Node block(Node n) {
        Map<String, Integer> before = new LinkedHashMap<>(locals);
        Node r = resolve(n);
        locals.clear();
        locals.putAll(before);
        return r;
    }

    private Node resolve(Node n) {
        Token t = n.at;
        Node r = new Node(n.op, t);
        r.name = n.name;
        switch (n.op) {
            case "BLOCK":
                for (Node k : n.kids)
                    try {
                        r.kids.add(resolve(k));
                    } catch (Bad e) {
                        // reported; the next lines may have their own problems
                        if (k.op.equals("VAR") && !locals.containsKey(k.kids.get(0).at.s)) local(k.kids.get(0).at);
                    }
                return r;
            case "NAME": return find(t);
            case "VAR": {
                Node v = resolve(n.kids.get(1));
                return new Node("SET", t, local(n.kids.get(0).at), v);
            }
            case "SET": {
                Node v = resolve(n.kids.get(1));
                return new Node("SET", t, store(n.kids.get(0), t), v);
            }
            case "PUSH": case "DROP": {
                Node v = resolve(n.kids.get(0));
                return new Node(n.op, t, v, store(n.kids.get(1), t));
            }
            case "INPUT": case "SWITCH": return new Node(n.op, t, store(n.kids.get(0), t), resolve(n.kids.get(1)));
            case "IF":
                r.kids.add(resolve(n.kids.get(0)));
                for (int i = 1; i < n.kids.size(); i++) r.kids.add(block(n.kids.get(i)));
                return r;
            case "WHILE": case "REPEAT":
                r.kids.add(resolve(n.kids.get(0)));
                loops++;
                r.kids.add(block(n.kids.get(1)));
                loops--;
                return r;
            case "EACH": case "RANGE": {
                boolean each = n.op.equals("EACH");
                Map<String, Integer> before = new LinkedHashMap<>(locals);
                r.kids.add(resolve(n.kids.get(1)));
                if (!each) r.kids.add(resolve(n.kids.get(2)));
                r.a = local(n.kids.get(0).at).a;
                Node at = each && n.kids.size() > 3 ? local(n.kids.get(3).at) : null;
                loops++;
                r.kids.add(block(n.kids.get(each ? 2 : 3)));
                loops--;
                if (at != null) r.kids.add(at);
                locals.clear();
                locals.putAll(before);
                return r;
            }
            case "STOP": case "SKIP":
                if (loops == 0) throw problem(t, m("\"" + t.s + "\" só funciona dentro de uma repetição.", "\"" + t.s + "\" only works inside a loop."), m("não há nada se repetindo aqui.", "nothing is being repeated here."), t.s.equals("stop") ? m("para sair de uma função use return; para voltar de uma tela use back.", "use return to leave a function and back to leave a screen.") : m("apague esta linha.", "delete this line."));
                return r;
            case "RETURN":
                if (!inFunction && !n.kids.isEmpty()) throw problem(t, m("Só funções devolvem um valor.", "Only functions return a value."), m("aqui ninguém receberia esse valor.", "nobody would receive this value here."), m("use só \"return\" para parar, ou guarde o valor em uma variável.", "use just \"return\" to stop, or store the value in a variable."));
                break;
            case "OPEN": case "BACK": {
                effect(t);
                if (n.op.equals("BACK")) return r;
                Token s = n.kids.get(0).at;
                if (!screenAt.containsKey(s.s)) throw problem(s, m("A tela \"" + s.s + "\" não existe.", "The screen \"" + s.s + "\" does not exist."), m("\"open\" mostra outra tela do aplicativo.", "\"open\" shows another screen of the app."), didYouMean(s.s, screenAt.keySet(), m("crie com: screen " + s.s + " ... end", "create it with: screen " + s.s + " ... end")));
                r.name = s.s;
                return r;
            }
            case "CALL": return call(n);
            case "BUTTON": case "ITEM": {
                r.kids.add(resolve(n.kids.get(0)));
                if (n.kids.size() == 1) return r;
                int f = frozen, l = loops;
                frozen = slots;
                loops = 0;
                tapping = true;
                r.kids.add(block(n.kids.get(1)));
                tapping = false;
                frozen = f;
                loops = l;
                return r;
            }
        }
        for (Node k : n.kids) r.kids.add(resolve(k));
        return r;
    }

    private Node call(Node n) {
        Token t = n.at;
        Node r = new Node("CALL", t);
        int own = functionAt.getOrDefault(t.s, -1), in = own < 0 ? function(t.s) : -1, min, max;
        if (own < 0 && in < 0) {
            if (foreign(t.s) != null && !foreign(t.s).equals("message")) throw unknown(t, TOP);
            Set<String> all = new LinkedHashSet<>(functionAt.keySet());
            for (String f : FUNCTIONS) all.add(f.substring(0, f.indexOf(':')));
            throw problem(t, m("A função \"" + t.s + "\" não existe.", "The function \"" + t.s + "\" does not exist."), m("o código chama uma função que ninguém criou.", "the code calls a function nobody created."), didYouMean(t.s, all, m("crie com: function " + t.s + "() ... end", "create it with: function " + t.s + "() ... end")));
        }
        if (own >= 0) min = max = functions.get(own).params.size();
        else {
            String[] f = FUNCTIONS[in].split(":", -1);
            min = Integer.parseInt(f[1]);
            max = Integer.parseInt(f[2]);
            if (f.length > 4) effect(t);
            if (f.length > 3 && !f[3].isEmpty()) permissions.add(f[3]);
            r = new Node("BUILTIN", t);
        }
        int c = n.kids.size();
        if (c < min || c > max) throw problem(t, m("\"" + t.s + "\" recebe " + count(min, max, " valor", " valores") + ", e aqui " + (c == 1 ? "há 1." : "há " + c + "."), "\"" + t.s + "\" takes " + count(min, max, " value", " values") + ", and there " + (c == 1 ? "is 1" : "are " + c) + " here."),
                m("os valores ficam entre os parênteses, separados por vírgula.", "the values go between the parentheses, separated by commas."), c < min ? m("acrescente o que falta.", "add what is missing.") : m("tire o que sobra.", "remove the extra ones."));
        r.a = own >= 0 ? own : in;
        for (Node k : n.kids) r.kids.add(resolve(k));
        return r;
    }

    private String count(int min, int max, String one, String many) { return min == max ? min + (min == 1 ? one : many) : min + m(" ou ", " or ") + max + many; }

    // ---------- result ----------

    private final ByteArrayOutputStream out = new ByteArrayOutputStream();
    private final Map<String, Integer> strings = new LinkedHashMap<>();

    private void number(int v) {
        for (; v > 127; v >>>= 7) out.write(v & 127 | 128);
        out.write(v);
    }

    private void string(byte[] b) {
        number(b.length);
        out.write(b, 0, b.length);
    }

    private static byte[] utf(String s) { return s.getBytes(StandardCharsets.UTF_8); }

    private void collect(Node n) {
        if (n.name != null && !n.op.equals("OPEN")) strings.putIfAbsent(n.name, strings.size());
        for (Node k : n.kids) collect(k);
    }

    private void write(Node n) {
        out.write(OPS.indexOf(n.op));
        number(n.at.line);
        int a = n.a;
        if (n.op.equals("OPEN")) for (int i = 0; i < screens.size(); i++) if (screens.get(i).name != null && screens.get(i).name.s.equals(n.name)) a = i;
        number(n.op.equals("OPEN") || n.name == null ? a : strings.get(n.name));
        number(n.kids.size());
        for (Node k : n.kids) write(k);
    }

    private void bodies(List<Body> l) {
        for (Body b : l) {
            string(utf(b.title != null ? b.title.s : ""));
            number(b.locals);
            number(b.params.size());
            string(utf(b.every));
            write(b.code);
        }
    }

    private byte[] program() {
        List<List<Body>> all = Arrays.asList(functions, screens, timers, starts);
        for (Global g : globals) collect(g.init);
        for (List<Body> l : all) for (Body b : l) collect(b.code);
        byte[] head = utf("#!native appvm\nSHL1");
        out.write(head, 0, head.length);
        string(utf(info.get("app")));
        number(strings.size());
        for (String s : strings.keySet()) string(utf(s));
        number(globals.size());
        number(functions.size());
        number(screens.size());
        for (Global g : globals) {
            string(utf(g.name.s));
            out.write(g.saved ? 1 : 0);
            write(g.init);
        }
        bodies(functions);
        bodies(screens);
        number(timers.size());
        bodies(timers);
        number(starts.size());
        bodies(starts);
        return out.toByteArray();
    }

    private static String slug(String s) {
        return Normalizer.normalize(s, Normalizer.Form.NFD).replaceAll("\\p{M}", "").toLowerCase().replaceAll("[^a-z0-9]+", "-").replaceAll("^-+|-+$", "");
    }

    // ---------- requests from userland/devtool.cpp ----------

    private static String take(DataInputStream in) throws IOException { return new String(bytes(in), StandardCharsets.UTF_8); }

    private static byte[] bytes(DataInputStream in) throws IOException {
        byte[] b = new byte[Integer.reverseBytes(in.readInt())];
        in.readFully(b);
        return b;
    }

    private static void put(ByteArrayOutputStream o, byte[]... all) {
        for (byte[] b : all) {
            for (int i = 0; i < 4; i++) o.write(b.length >> (8 * i));
            o.write(b, 0, b.length);
        }
    }

    private static byte[] answer(int status, String text) {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        put(o, utf(String.valueOf(status)), utf(text));
        return o.toByteArray();
    }

    /** Request: language, user, arguments and project files. Answer: status, message and files to write. */
    public static byte[] run(byte[] request) throws IOException {
        DataInputStream in = new DataInputStream(new java.io.ByteArrayInputStream(request));
        boolean en = take(in).equals("en");
        String user = take(in);
        int n = Integer.parseInt(take(in));
        String[] args = new String[n];
        for (int i = 0; i < n; i++) args[i] = take(in);
        Map<String, String> files = new LinkedHashMap<>();
        while (in.available() > 0) {
            String p = take(in);
            files.put(p, take(in));
        }
        if (n == 0) return answer(2, en ? "usage: shield-compiler <project folder or .shield file>\n" : "uso: shield-compiler <pasta do projeto ou arquivo .shield>\n");
        String path = args[0].replaceAll("(?<=.)/+$", ""), source = files.get(path);
        if (source == null) source = files.get(path = path + "/main.shield");
        if (source == null) return answer(1, (en ? "shield-compiler: there is no main.shield in " : "shield-compiler: não há main.shield em ") + args[0] + "\n"
                + (en ? "Create a project with: shield-tools new " : "Crie um projeto com: shield-tools new ") + "my-app\n");
        Main c = new Main(en, path.substring(path.lastIndexOf('/') + 1), source);
        c.parse();
        c.check();
        if (!c.problems.isEmpty()) return answer(1, c.report());

        String dir = (path.contains("/") ? path.substring(0, path.lastIndexOf('/')) : ".") + "/build/", id = slug(c.info.get("app")), color = c.info.getOrDefault("color", "blue");
        String version = c.info.getOrDefault("version", "1.0"), title = c.info.get("app");
        byte[] program = c.program();
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        put(o, utf("0"), utf((en ? "Compiled: " : "Compilado: ") + title + " " + version + "\n"));
        put(o, utf(dir + "run"), utf("x"), program);
        put(o, utf(dir + "id"), utf("-"), utf("app-" + id + "\n"));
        put(o, utf(dir + "package/manifest"), utf("-"), utf("name=app-" + id + "\nversion=" + version + "\ntitle=" + title + "\nauthor=" + user + "\ndescription=" + c.info.getOrDefault("about", title)
                + "\npermissions=" + String.join(",", c.permissions) + "\n"));
        put(o, utf(dir + "package/root/usr/lib/apps/" + id + ".run"), utf("x"), program);
        put(o, utf(dir + "package/root/usr/share/applications/" + id + ".app"), utf("-"), utf("name=" + title + "\nicon=" + c.info.getOrDefault("icon", "package") + "\ncolor="
                + COLORS.getOrDefault(color, color.replace("#", "")) + "\ntype=program\norder=50\n"));
        return o.toByteArray();
    }

    /** Used by the tests on a computer. */
    public static void main(String[] a) throws IOException {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int r; (r = System.in.read(buf)) > 0; ) b.write(buf, 0, r);
        System.out.write(run(b.toByteArray()));
        System.out.flush();
    }
}
