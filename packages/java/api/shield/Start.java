package shield;

import java.io.ByteArrayOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PrintStream;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.Arrays;

/** Runs the Main class of the program. Called by the system. */
public final class Start {
    private Start() {}

    public static void main(String[] a) { run(new FileInputStream(FileDescriptor.in), new FileOutputStream(FileDescriptor.out)); }

    /** Text for the Terminal. */
    private static final class Out extends OutputStream {
        private final int fd;
        private final ByteArrayOutputStream line = new ByteArrayOutputStream();

        Out(int fd) { this.fd = fd; }

        @Override
        public synchronized void write(int b) {
            line.write(b);
            if (b == '\n' || line.size() > 8000) flush();
        }

        @Override
        public synchronized void flush() {
            if (line.size() == 0) return;
            byte[] b = line.toByteArray();
            line.reset();
            Channel.call("out", fd, b);
        }
    }

    private static final class In extends InputStream {
        private byte[] line = new byte[0];
        private int at;

        @Override
        public int read() {
            byte[] b = new byte[1];
            return read(b, 0, 1) < 0 ? -1 : b[0] & 255;
        }

        @Override
        public synchronized int read(byte[] b, int off, int n) {
            if (n == 0) return 0;
            if (at == line.length) {
                System.out.flush();
                line = Channel.ask("in");
                at = 0;
                if (line.length == 0) return -1;
            }
            int k = Math.min(n, line.length - at);
            System.arraycopy(line, at, b, off, k);
            at += k;
            return k;
        }

        @Override
        public synchronized int available() { return line.length - at; }
    }

    public static void run(InputStream in, OutputStream out) {
        Channel.open(in, out);
        byte[][] i = Channel.call("info");
        for (int k = 0; k < 4; k++) Shield.info[k] = Channel.text(i[k + 1]);
        String name = Channel.text(i[5]);
        String[] args = new String[i.length - 6];
        for (int k = 0; k < args.length; k++) args[k] = Channel.text(i[k + 6]);
        Thread t = new Thread(null, () -> program(name, args), "main", 8 << 20);
        t.setDaemon(false);
        t.start();
    }

    private static void program(String name, String[] args) {
        App app = null;
        int status = 0;
        try {
            System.setOut(new PrintStream(new Out(1), false, "UTF-8"));
            System.setErr(new PrintStream(new Out(2), false, "UTF-8"));
            System.setIn(new In());
            Class<?> c = Class.forName(main(), true, Start.class.getClassLoader());
            if (App.class.isAssignableFrom(c)) {
                java.lang.reflect.Constructor<?> k = c.getDeclaredConstructor();
                k.setAccessible(true);
                app = (App) k.newInstance();
                app.loop(name);
            } else {
                Method m = c.getDeclaredMethod("main", String[].class);
                m.setAccessible(true);
                m.invoke(null, (Object) args);
            }
        } catch (Throwable e) {
            while (e instanceof InvocationTargetException && e.getCause() != null) e = e.getCause();
            String why = explain(e);
            if (app != null || name.length() > 0) (app != null ? app : new App() { @Override protected void screen() {} }).failed(why);
            else System.err.println(why);
            status = 1;
        }
        Shield.exit(status);
    }

    /** The class to run: Main, or the one the java command chose (shield.Launch, made by it). */
    private static String main() {
        try {
            java.lang.reflect.Field f = Class.forName("shield.Launch", true, Start.class.getClassLoader()).getDeclaredField("MAIN");
            f.setAccessible(true);
            return (String) f.get(null);
        } catch (ReflectiveOperationException | LinkageError e) {
            return "Main";
        }
    }

    private static String explain(Throwable e) {
        boolean en = Shield.english();
        String where = "";
        for (StackTraceElement s : e.getStackTrace())
            if (s.getLineNumber() > 0 && !s.getClassName().startsWith("java") && !s.getClassName().startsWith("shield.") && !s.getClassName().startsWith("android") && !s.getClassName().startsWith("libcore")
                    && !s.getClassName().startsWith("jdk.") && !s.getClassName().startsWith("sun.") && !s.getClassName().startsWith("dalvik")) {
                where = s.getFileName() + (en ? ", line " : ", linha ") + s.getLineNumber() + ": ";
                break;
            }
        String m = e.getMessage() == null ? "" : e.getMessage(), what;
        if (e instanceof ShieldException) what = m;
        else if (e instanceof StackOverflowError) what = en ? "a method calls itself without stopping" : "um método chama a si mesmo sem parar";
        else if (e instanceof OutOfMemoryError) what = en ? "the program used too much memory" : "o programa usou memória demais";
        else if (e instanceof NullPointerException) what = (en ? "something that is null (empty) was used. " : "algo que é null (vazio) foi usado. ") + m;
        else if (e instanceof IndexOutOfBoundsException) what = (en ? "this position does not exist: " : "esta posição não existe: ") + m;
        else if (e instanceof NumberFormatException) what = (en ? "this text is not a number: " : "este texto não é um número: ") + m;
        else if (e instanceof ClassNotFoundException || e instanceof NoSuchMethodException) what = (en ? "the Main class needs to extend App or have a main method. " : "a classe Main precisa estender App ou ter um método main. ") + m;
        else what = e.getClass().getSimpleName() + (m.isEmpty() ? "" : ": " + m);
        return where + what;
    }
}
