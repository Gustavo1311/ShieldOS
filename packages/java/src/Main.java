import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.lang.reflect.InvocationTargetException;
import java.net.URL;
import java.net.URLConnection;
import java.net.URLStreamHandler;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Java compiler of Shield OS, started by userland/devtool.cpp. This part only opens the library of
 * the package (compiler, messages and the shield API), straight to memory; the work is in compiler/Build.java.
 */
public final class Main {
    private static Map<String, byte[]> library;
    private static Class<?> build;

    private Main() {}

    /** Files of the library, for code that asks its class loader for them. */
    private static final class Library extends ClassLoader {
        Library() { super(Object.class.getClassLoader()); }

        @Override
        protected Class<?> findClass(String name) throws ClassNotFoundException {
            byte[] b = library.get(name.replace('.', '/') + ".class");  // only on a computer
            if (b == null) throw new ClassNotFoundException(name);
            return defineClass(name, b, 0, b.length);
        }

        @Override
        protected URL findResource(String name) {
            byte[] b = library.get(name);
            if (b == null) return null;
            try {
                return new URL("library", "", -1, "/" + name, new URLStreamHandler() {
                    @Override
                    protected URLConnection openConnection(URL u) {
                        return new URLConnection(u) {
                            @Override public void connect() {}
                            @Override public InputStream getInputStream() { return new ByteArrayInputStream(b); }
                        };
                    }
                });
            } catch (IOException e) {
                return null;
            }
        }
    }

    private static void open(byte[] zip) throws IOException, ReflectiveOperationException {
        Map<String, byte[]> m = new HashMap<>();
        byte[] buf = new byte[65536];
        try (ZipInputStream z = new ZipInputStream(new ByteArrayInputStream(zip))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                ByteArrayOutputStream o = new ByteArrayOutputStream();
                for (int n; (n = z.read(buf)) > 0; ) o.write(buf, 0, n);
                m.put(e.getName(), o.toByteArray());
            }
        }
        library = m;
        ClassLoader l = new Library();
        byte[] dex = m.remove("classes.dex");
        if (dex != null) l = (ClassLoader) Class.forName("dalvik.system.InMemoryDexClassLoader").getConstructor(ByteBuffer.class, ClassLoader.class).newInstance(ByteBuffer.wrap(dex), l);
        build = l.loadClass("Build");
    }

    private static byte[] bytes(DataInputStream in) throws IOException {
        byte[] b = new byte[Integer.reverseBytes(in.readInt())];
        in.readFully(b);
        return b;
    }

    private static String text(DataInputStream in) throws IOException { return new String(bytes(in), StandardCharsets.UTF_8); }

    /** Request: library, language, user, arguments and project files. Answer: status, message and files to write. */
    public static synchronized byte[] run(byte[] request) throws Throwable {
        DataInputStream in = new DataInputStream(new ByteArrayInputStream(request));
        byte[] zip = bytes(in);
        if (build == null) open(zip);
        boolean english = text(in).equals("en");
        String user = text(in);
        String[] args = new String[Integer.parseInt(text(in))];
        for (int i = 0; i < args.length; i++) args[i] = text(in);
        Map<String, byte[]> files = new LinkedHashMap<>();
        while (in.available() > 0) files.put(text(in), bytes(in));
        // deep expressions need more room than the thread of the kernel has
        byte[][] out = new byte[1][];
        Throwable[] failed = new Throwable[1];
        Thread t = new Thread(null, () -> {
            try {
                out[0] = (byte[]) build.getMethod("run", boolean.class, String.class, String[].class, Map.class, Map.class).invoke(null, english, user, args, files, library);
            } catch (InvocationTargetException e) {
                failed[0] = e.getCause();
            } catch (Throwable e) {
                failed[0] = e;
            }
        }, "javac", 16 << 20);
        t.start();
        t.join();
        if (failed[0] != null) throw failed[0];
        return out[0];
    }

    /** Used by the tests on a computer. */
    public static void main(String[] a) throws Throwable {
        ByteArrayOutputStream b = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        for (int r; (r = System.in.read(buf)) > 0; ) b.write(buf, 0, r);
        System.out.write(run(b.toByteArray()));
        System.out.flush();
        System.exit(0);
    }
}
