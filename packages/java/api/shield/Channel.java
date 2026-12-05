package shield;

import java.io.BufferedOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.LinkedBlockingQueue;

/**
 * Requests to Shield OS. This process has no files, network or hardware of its own: everything goes
 * through here and the kernel decides. Many threads may ask at the same time.
 */
final class Channel {
    private static final int MAX = 32 << 20;
    private static DataInputStream in;
    private static DataOutputStream out;
    private static int last;
    private static boolean closed;
    private static final Map<Integer, byte[][]> answers = new HashMap<>();
    /** What happened in the window. null-free: the process ends when the connection does. */
    static final LinkedBlockingQueue<String[]> events = new LinkedBlockingQueue<>();

    private Channel() {}

    static void open(InputStream i, OutputStream o) {
        in = new DataInputStream(i);
        out = new DataOutputStream(new BufferedOutputStream(o, 65536));
        Thread t = new Thread(Channel::listen, "shield");
        t.setDaemon(true);
        t.start();
    }

    private static void listen() {
        try {
            for (;;) {
                int size = in.readInt(), id = in.readInt();
                byte[][] f = new byte[in.readInt()][];
                for (int i = 0; i < f.length; i++) {
                    int n = in.readInt();
                    if (n < 0 || n > size) throw new IOException();
                    in.readFully(f[i] = new byte[n]);
                }
                if (id == 0) {
                    String[] e = new String[4];
                    for (int i = 0; i < 4; i++) e[i] = i < f.length ? text(f[i]) : "";
                    events.add(e);
                } else synchronized (answers) {
                    answers.put(id, f);
                    answers.notifyAll();
                }
            }
        } catch (IOException e) {
            synchronized (answers) {
                closed = true;
                answers.notifyAll();
            }
            Runtime.getRuntime().halt(0);  // the window was closed or the program was stopped
        }
    }

    static String text(byte[] b) { return new String(b, StandardCharsets.UTF_8); }

    static byte[] bytes(String s) { return s.getBytes(StandardCharsets.UTF_8); }

    /** First field of the answer: 0, or a negative error. */
    static byte[][] call(Object... args) {
        int id;
        synchronized (answers) {
            id = ++last;
        }
        try {
            synchronized (Channel.class) {
                byte[][] f = new byte[args.length][];
                long size = 8;
                for (int i = 0; i < f.length; i++) {
                    f[i] = args[i] instanceof byte[] ? (byte[]) args[i] : bytes(String.valueOf(args[i]));
                    size += 4 + f[i].length;
                }
                if (size > MAX) throw new ShieldException(-27, "32 MB");
                out.writeInt((int) size);
                out.writeInt(id);
                out.writeInt(f.length);
                for (byte[] b : f) {
                    out.writeInt(b.length);
                    out.write(b);
                }
                out.flush();
            }
            synchronized (answers) {
                while (!answers.containsKey(id)) {
                    if (closed) throw new ShieldException(-32, "");
                    answers.wait();
                }
                return answers.remove(id);
            }
        } catch (IOException e) {
            throw new ShieldException(-32, "");
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new ShieldException(-4, "");
        }
    }

    /** Like call, but an error stops the program unless it is caught. Answers the second field. */
    static byte[] ask(Object... args) {
        byte[][] r = call(args);
        int status = Integer.parseInt(text(r[0]));
        if (status < 0) throw new ShieldException(status, r.length > 1 ? text(r[1]) : "");
        return r.length > 1 ? r[1] : new byte[0];
    }
}
