package com.shield.app.ui;

import android.util.Log;

import dalvik.system.InMemoryDexClassLoader;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.HashMap;
import java.util.Map;
import java.util.function.Consumer;

/**
 * Opens apps with a window installed by .spi packages.
 * The kernel only hands over the code if the signature matches the key stored in the APK.
 * The check is repeated on every opening and the code goes straight to memory.
 */
final class AppLoader {
    /** Version of the interface offered to the apps. Raise it when removing or changing something they use. */
    static final int API = 3;
    static String key = "";

    private AppLoader() {}

    static Map<String, String> parse(String desktop) {
        Map<String, String> m = new HashMap<>();
        for (String l : desktop.split("\n")) {
            int eq = l.indexOf('=');
            if (eq > 0) m.put(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
        }
        return m;
    }

    static int number(String s, int radix, int def) {
        try {
            return Integer.parseInt(s, radix);
        } catch (NumberFormatException e) {
            return def;
        }
    }

    static void load(Shell shell, String id, Consumer<ShellApp> cb) { load(shell, id, cb, null); }

    /** reserve: what to do instead of refusing, when the code of the package cannot be used (a copy in the APK). */
    static void load(Shell shell, String id, Consumer<ShellApp> cb, Runnable reserve) {
        Session.call(r -> {
            if (!r.ok() && reserve != null) {
                Log.w("Shield", "app " + id + ": " + r.error() + "; using the copy of the APK");
                reserve.run();
                return;
            }
            if (!r.ok()) {
                refuse(shell, r.status == Session.EPERM ? T.t("O código não tem a assinatura esperada. Desinstale o aplicativo em Configurações > Aplicativos e instale de novo.") : r.error());
                return;
            }
            int cut = 0;
            while (cut < r.data.length && r.data[cut] != 0) cut++;
            Map<String, String> d = parse(new String(r.data, 0, cut, StandardCharsets.UTF_8));
            if (number(d.get("api"), 10, 0) != API) {
                if (reserve != null) reserve.run();
                else refuse(shell, T.t("Esta versão não combina com o sistema. Conecte à internet e abra o Shield App de novo para atualizar."));
                return;
            }
            ShellApp app;
            try {
                ByteBuffer dex = ByteBuffer.wrap(Arrays.copyOfRange(r.data, cut + 1, r.data.length));
                Class<?> c = new InMemoryDexClassLoader(dex, Shell.class.getClassLoader()).loadClass(d.get("class"));
                app = (ShellApp) c.getConstructor(Shell.class).newInstance(shell);
            } catch (ReflectiveOperationException | LinkageError | ClassCastException e) {
                if (reserve != null) {
                    Log.w("Shield", "app " + id + ": " + e + "; using the copy of the APK");
                    reserve.run();
                } else {
                    refuse(shell, T.t("O aplicativo não pôde ser iniciado: %s", e));
                }
                return;
            }
            cb.accept(app);
        }, "app", id, key);
    }

    /** Part of the system: answers the object, or null with the reason in why[0]. Works before logging in. */
    static void module(Shell shell, String pkg, Class<?> kind, String[] why, Consumer<Object> cb) {
        Session.call(r -> {
            if (!r.ok()) {
                why[0] = r.status == Session.EPERM ? T.t("assinatura inválida") : r.error();
                cb.accept(null);
                return;
            }
            int cut = 0;
            while (cut < r.data.length && r.data[cut] != 0) cut++;
            Map<String, String> d = parse(new String(r.data, 0, cut, StandardCharsets.UTF_8));
            if (number(d.get("api"), 10, 0) != API) {
                why[0] = T.t("versão diferente do sistema");
                cb.accept(null);
                return;
            }
            try {
                ByteBuffer dex = ByteBuffer.wrap(Arrays.copyOfRange(r.data, cut + 1, r.data.length));
                Class<?> c = new InMemoryDexClassLoader(dex, Shell.class.getClassLoader()).loadClass(d.get("module.class"));
                Object o = c.getConstructor(Shell.class).newInstance(shell);
                if (!kind.isInstance(o)) throw new ClassCastException(c.getName());
                cb.accept(o);
            } catch (ReflectiveOperationException | LinkageError | RuntimeException e) {
                Throwable t = e.getCause() != null ? e.getCause() : e;
                why[0] = String.valueOf(t);
                android.util.Log.e("Shield", "module " + pkg, t);
                cb.accept(null);
            }
        }, "module", pkg, key);
    }

    private static void refuse(Shell shell, String why) {
        shell.notOpened();
        shell.dialog(T.t("Aplicativo recusado"), why, null).button(T.t("Fechar"), Ui.FLAT, null);
    }
}
