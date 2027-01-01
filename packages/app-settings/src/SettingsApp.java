package com.shield.app.ui.apps;

import android.os.Build;
import android.view.Gravity;
import android.view.View;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.shield.app.R;
import com.shield.app.hal.Biometric;
import com.shield.app.hal.DeviceInfo;
import com.shield.app.ui.Media;
import com.shield.app.ui.Session;
import com.shield.app.ui.Shell;
import com.shield.app.ui.ShellApp;
import com.shield.app.ui.T;
import com.shield.app.ui.Theme;
import com.shield.app.ui.Ui;

import java.util.ArrayList;
import java.util.List;
import java.util.function.Supplier;

public final class SettingsApp extends ShellApp {
    private String section;

    public SettingsApp(Shell s) { super(s); }

    @Override
    public void start() {
        push(page(T.t("Configurações")).body(Ui.page(c,
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_palette, T.t("Aparência"), T.t("Tema, tamanho do texto, cor e papel de parede"), v -> appearance()))
                        .add(Ui.nextRow(c, R.drawable.ic_touch, T.t("Toque e gestos"), T.t("Linha de baixo, barra de cima e trocar de aplicativo"), v -> shell.launch("shield-touchscreen", null)))
                        .add(Ui.nextRow(c, R.drawable.ic_bell, T.t("Notificações"), T.t("Não perturbe e o que cada aplicativo pode avisar"), v -> shell.launch("shield-notify", null)))
                        .add(Ui.nextRow(c, R.drawable.ic_usb, T.t("Dispositivos USB"), T.t("Pen drives, teclado, mouse e controles"), v -> shell.launch("shield-usb", null))),
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_net, T.t("Rede"), T.t("Conexão, acesso dos aplicativos, uso de dados e firewall"), v -> shell.launch("shield-net", null)))
                        .add(Ui.nextRow(c, R.drawable.ic_shield, T.t("Privacidade"), T.t("Localização, câmera e sensores"), v -> privacy(null)))
                        .add(Ui.nextRow(c, R.drawable.ic_user, T.t("Conta"), T.t("Senha, digital e rosto"), v -> account(null)))
                        .add(Ui.nextRow(c, R.drawable.ic_users, T.t("Contas"), T.t("Quem usa este sistema"), v -> accounts(null))),
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_grid, T.t("Aplicativos"), T.t("Instalar, desinstalar, permissões e informações"), v -> apps(null)))
                        .add(Ui.nextRow(c, R.drawable.ic_update, T.t("Atualizações"), T.t("Novas versões do sistema e dos aplicativos"), v -> shell.launch("update-center", null))),
                new Ui.Group(c, null, null)
                        .add(Ui.nextRow(c, R.drawable.ic_language, T.t("Idioma e região"), (T.lang().equals("en") ? "English" : "Português") + T.t(", fuso horário e formato da hora"), v -> shell.launch("system-locales", null)))
                        .add(Ui.nextRow(c, R.drawable.ic_info, T.t("Sobre"), T.t("Versão, aparelho e restauração"), v -> about())))));
        if ("appearance".equals(section)) appearance();
    }

    @Override
    public boolean back() {
        section = null;
        return super.back();
    }

    private void appearance() {
        section = "appearance";
        Ui.Group style = new Ui.Group(c, T.t("Estilo"), null).add(Ui.switchRow(c, R.drawable.ic_moon, T.t("Tema escuro"), null, Theme.dark, on -> {
            Theme.dark = on;
            shell.restyle();
        }));
        Ui.Group colors = new Ui.Group(c, T.t("Cor de destaque"), null);
        View grid = Ui.accents(c, shell::restyle);
        colors.add(grid);
        Ui.Group walls = new Ui.Group(c, T.t("Papel de parede"), null);
        for (int i = 0; i < Theme.WALLPAPER_NAMES.length; i++) {
            int n = i;
            walls.add(Ui.row(c, 0, T.t(Theme.WALLPAPER_NAMES[i]), null, Theme.wallpaper == i ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> {
                Theme.wallpaper = n;
                shell.restyle();
            }));
        }
        Ui.Group size = new Ui.Group(c, T.t("Tamanho do texto"), T.t("Assim fica o texto dos aplicativos."));
        for (int i = 0; i < Theme.TEXT_SCALES.length; i++) {
            float k = Theme.TEXT_SCALES[i];
            boolean on = Math.abs(Theme.textScale - k) < 0.01f;
            android.widget.LinearLayout row = Ui.row(c, 0, T.t(Theme.TEXT_SCALE_NAMES[i]), Math.round(k * 100) + "%", on ? Ui.icon(c, R.drawable.ic_check, Theme.accentText(), 20) : null, v -> {
                Theme.textScale = k;
                shell.restyle();
            });
            row.setContentDescription(T.t("Tamanho do texto: %s", T.t(Theme.TEXT_SCALE_NAMES[i])) + (on ? ", " + T.t("escolhido") : ""));
            size.add(row);
        }
        detail(page(T.t("Aparência")).body(Ui.page(c, style, size, colors, walls)));
    }

    private void privacy(Page reuse) {
        section = null;
        Page p = reuse != null ? reuse : page(T.t("Privacidade"));
        if (reuse == null) detail(p);
        Session.call(r -> {
            String[][] k = {{"location", T.t("Localização"), T.t("GPS e redes próximas")},
                    {"camera", T.t("Câmera"), T.t("Fotos e vídeos")}, {"microphone", T.t("Microfone"), T.t("Som dos vídeos")}, {"sensors", T.t("Sensores"), T.t("Movimento, luz e bússola")},
                    {"vibrator", T.t("Vibração"), ""}};  // the network is in Settings > Network (shield-net)
            int[] ic = {R.drawable.ic_location, R.drawable.ic_camera, R.drawable.ic_mic, R.drawable.ic_sensors, R.drawable.ic_vibrator};
            Ui.Group g = new Ui.Group(c, T.t("Acesso ao aparelho"), T.t("Desligado aqui, nenhum programa consegue usar."));
            for (int i = 0; i < k.length; i++) {
                String key = k[i][0];
                g.add(Ui.switchRow(c, ic[i], k[i][1], k[i][2], r.text().contains(key + "=on"), on -> shell.setPrivacy(key, on, () -> privacy(p))));
            }
            p.body(Ui.page(c, g));
        }, "read", "/sys/kernel/privacy");
    }

    private void account(Page reuse) {
        section = null;
        Page p = reuse != null ? reuse : page(T.t("Conta"));
        if (reuse == null) detail(p);
        EditText a = Ui.entry(c, T.t("Senha atual"), true), b = Ui.entry(c, T.t("Nova senha"), true), d = Ui.entry(c, T.t("Repita a nova senha"), true);
        LinearLayout form = Ui.column(c);
        form.addView(Ui.bold(Ui.text(c, T.t("Trocar senha"), 15, Theme.fg())), Ui.wide(0));
        form.addView(a, Ui.wide(10));
        form.addView(b, Ui.wide(10));
        form.addView(d, Ui.wide(10));
        form.addView(Ui.button(c, T.t("Trocar senha"), Ui.SUGGESTED, v -> {
            String n = b.getText().toString();
            if (n.length() < 6) {
                shell.toast(T.t("Use pelo menos 6 caracteres"));
                return;
            }
            if (!n.equals(d.getText().toString())) {
                shell.toast(T.t("As senhas não conferem"));
                return;
            }
            shell.hideKeyboard();
            Session.call(r -> {
                shell.toast(r.ok() ? T.t("Senha trocada") : r.error());
                for (EditText e : new EditText[] {a, b, d}) e.setText("");
            }, "run", a.getText() + "\n" + n + "\n" + n + "\n", "passwd");
        }), Ui.wide(12));
        p.body(Ui.page(c,
                new Ui.Group(c, null, null).add(Ui.row(c, R.drawable.ic_user, shell.user(), shell.isAdmin() ? T.t("Conta administradora") : T.t("Conta comum"), null, null))
                        .add(Ui.nextRow(c, R.drawable.ic_lock, T.t("Bloquear agora"), null, v -> shell.lock())),
                biometrics(p), form));
    }

    // ---------- apps ----------

    private boolean showSystem;
    private Page appsPage;

    /** Apps with a window. The ones of the system only appear when asked. */
    private void apps(Page reuse) {
        section = null;
        Page p = reuse != null ? reuse : page(T.t("Aplicativos"));
        if (reuse == null) {
            p.action(R.drawable.ic_plus, T.t("Instalar de um arquivo"), v -> shell.platform.pickFile((n, data) -> {
                String f = "/tmp/" + n.replaceAll("[^A-Za-z0-9._-]", "_");
                Session.call(r -> {
                    if (r.ok()) shell.launch("installer", f);
                    else shell.toast(r.error());
                }, "write", f, data);
            }));
            detail(p);
        }
        appsPage = p;
        Session.call(pk -> Session.call(pre -> {
            List<String> factory = java.util.Arrays.asList(pre.text().split("\\s+"));
            java.util.Map<String, String[]> info = new java.util.HashMap<>();
            for (String[] x : pk.rows(9)) info.put(x[0], x);
            Ui.Group options = new Ui.Group(c, null, null).add(Ui.switchRow(c, R.drawable.ic_settings, T.t("Mostrar aplicativos do sistema"), null, showSystem, on -> {
                showSystem = on;
                apps(p);
            }));
            Ui.Group list = new Ui.Group(c, null, null);
            int n = 0;
            java.util.Set<String> withWindow = new java.util.HashSet<>();
            for (String[] a : shell.windowApps()) withWindow.add(a[2]);
            for (String[] a : shell.windowApps()) {
                boolean system = a[2].isEmpty() || factory.contains(a[2]);
                if (system && !showSystem) continue;
                String[] x = info.get(a[2]);
                n++;
                String sub = (x == null ? "" : T.t("Versão %s", x[1]) + "  ·  ") + (system ? T.t("Sistema") : T.t("Instalado por você"));
                LinearLayout row = Ui.row(c, 0, a[1], sub, Ui.icon(c, R.drawable.ic_next, Theme.dim(), 18), v -> appInfo(a, x, system));
                android.widget.ImageView icon = new android.widget.ImageView(c);
                icon.setImageDrawable(shell.appIcon(a[0]));
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(Theme.dp(36), Theme.dp(36));
                lp.setMarginEnd(Theme.dp(4));
                row.addView(icon, 0, lp);
                list.add(row);
            }
            // packages without a window (commands of the Terminal) and the ones that can be installed
            Ui.Group tools = new Ui.Group(c, T.t("Ferramentas de linha de comando"), T.t("Programas usados pelo Terminal.")),
                    avail = new Ui.Group(c, T.t("Disponíveis para instalar"), T.t("Vieram com o sistema e foram removidos, ou estão no repositório."));
            int nt = 0, na = 0;
            List<String[]> rows = new java.util.ArrayList<>(info.values());
            rows.sort((x, y) -> label(x).compareToIgnoreCase(label(y)));
            for (String[] x : rows) {
                boolean have = x[7].equals("installed");
                if (have && withWindow.contains(x[0])) continue;
                if (have) {
                    String[] a = {"", label(x), x[0], shell.required(x[0]) ? "1" : "", ""};
                    boolean system = factory.contains(x[0]);
                    tools.add(Ui.nextRow(c, R.drawable.ic_package, label(x), T.t("Versão %s", x[1]) + "  ·  " + (system ? T.t("Sistema") : T.t("Instalado por você")), v -> appInfo(a, x, system)));
                    nt++;
                } else {
                    avail.add(Ui.nextRow(c, R.drawable.ic_download, label(x), x[2], v -> available(x)));
                    na++;
                }
            }
            p.body(Ui.page(c, options, n > 0 ? list : Ui.status(c, R.drawable.ic_grid, T.t("Nenhum aplicativo instalado"), T.t("Ligue a opção acima para ver os do sistema.")),
                    nt > 0 ? tools : null, na > 0 ? avail : null));
        }, "read", "/etc/spi/preinstall"), "packages");
    }

    private static String label(String[] x) { return x[5].isEmpty() ? x[0] : x[5]; }

    /** A package that is not installed: what it is and the button to install it. */
    private void available(String[] x) {
        Page p = page(label(x));
        Ui.Group info = new Ui.Group(c, null, null)
                .add(Ui.row(c, R.drawable.ic_info, x[2].isEmpty() ? label(x) : x[2], T.t("Versão %s", x[1]) + (x[3].isEmpty() ? "" : "  ·  " + x[3]), null, null));
        push(p.body(Ui.page(c, info, Ui.button(c, T.t("Instalar"), Ui.SUGGESTED, v -> {
            pop();
            shell.launch("installer", x[8]);
        }))));
    }

    private static final String[][] PERMS = /* translate */ {{"net", "Rede"}, {"location", "Localização"}, {"sensors", "Sensores"}, {"vibrator", "Vibração"}, {"files", "Arquivos"}, {"commands", "Comandos"}};

    /** Switches of the permissions a package asked for, or null. x is a line of "packages". */
    static Ui.Group permissions(Shell shell, String[] x, Runnable after) {
        if (x[4].isEmpty()) return null;
        Ui.Group perms = new Ui.Group(shell.getContext(), T.t("Permissões"), T.t("O programa só acessa o que você ligar aqui."));
        for (String[] q : PERMS) {
            if (!java.util.Arrays.asList(x[4].split("[, ]+")).contains(q[0])) continue;
            perms.add(Ui.switchRow(shell.getContext(), 0, T.t(q[1]), null, java.util.Arrays.asList(x[6].split(",")).contains(q[0]), on -> shell.admin(T.t("Para mudar as permissões."), r -> {
                if (r.ok()) shell.toast(on ? T.t("Permissão concedida") : T.t("Permissão retirada"));
                else if (r.status != Session.EACCES) shell.dialog(T.t("Não foi possível concluir"), r.error(), null).button(T.t("Fechar"), Ui.FLAT, null);
                after.run();
            }, "perms", on ? "grant" : "revoke", x[0], q[0])));
        }
        return perms;
    }

    /** a: id, name and package. x: line of "packages", or null for the ones inside Shield App. */
    private void appInfo(String[] a, String[] x, boolean system) {
        Page p = page(a[1]);
        push(p);
        String pkg = a[2], data = pkg.isEmpty() ? "" : shell.dataDir(pkg);
        Session.call(d -> {
            Ui.Group info = new Ui.Group(c, null, null);
            if (x != null) {
                info.add(Ui.row(c, R.drawable.ic_info, x[2].isEmpty() ? a[1] : x[2], T.t("Versão %s", x[1]) + (x[3].isEmpty() ? "" : "  ·  " + x[3]), null, null));
                info.add(Ui.row(c, R.drawable.ic_package, T.t("Pacote"), pkg, null, null));
            }
            boolean part = a[3].equals("1");  // lock screen, home screen, notifications...: without them the system does not work
            info.add(Ui.row(c, R.drawable.ic_shield, part ? T.t("Parte do sistema") : system ? T.t("Aplicativo do sistema") : T.t("Instalado por você"),
                    pkg.isEmpty() ? T.t("Faz parte do Shield App e não pode ser removido.") : part ? T.t("Necessário para o sistema: não pode ser removido.")
                            : system ? T.t("Remover pede a senha de administrador.") : null, null, null));
            for (String b : shell.broken())
                if (b.startsWith(pkg + ":")) info.add(Ui.row(c, R.drawable.ic_info, T.t("Não abriu"), b.substring(pkg.length() + 1).trim(), null, null));
            Ui.Group perms = x != null && x[7].equals("installed") ? permissions(shell, x, () -> {
                pop();
                Session.call(pk -> {
                    for (String[] y : pk.rows(9)) if (y[0].equals(pkg)) appInfo(a, y, system);
                }, "packages");
            }) : null;
            LinearLayout buttons = Ui.column(c);
            if (a[4].equals("1")) buttons.addView(Ui.button(c, T.t("Abrir"), Ui.SUGGESTED, v -> shell.launch(a[0], null)), Ui.wide(0));
            boolean bad = false;
            for (String b : shell.broken()) bad |= b.startsWith(pkg + ":");
            if (bad) buttons.addView(Ui.button(c, T.t("Reinstalar"), Ui.SUGGESTED, v -> shell.repair()), Ui.wide(10));
            if (!pkg.isEmpty())  // /data/System or /data/user of the account
                buttons.addView(Ui.button(c, T.t("Apagar dados"), Ui.FLAT, v -> shell.dialog(T.t("Apagar os dados de %s?", a[1]), T.t("O que o aplicativo guardou é apagado. Não é possível desfazer."), null)
                        .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> Session.call(r -> Session.call(q -> {
                            shell.toast(r.ok() ? T.t("Dados apagados") : r.error());
                            pop();
                            appInfo(a, x, system);
                        }, "run", "", "mkdir", "-p", "--", data), "run", "", "rm", "-r", "--", data))
                        .button(T.t("Cancelar"), Ui.FLAT, null)), Ui.wide(10));
            if (!pkg.isEmpty() && !part)
                buttons.addView(Ui.button(c, T.t("Desinstalar"), Ui.DESTRUCTIVE, v -> shell.uninstall(pkg, a[1], () -> {
                    pop();
                    apps(appsPage);
                })), Ui.wide(10));
            p.body(Ui.page(c, info, perms, buttons));
        }, "exists", data);
    }

    // ---------- fingerprint and face ----------

    private View biometrics(Page p) {
        if (!Biometric.supported(c, Biometric.STRONG)) return null;
        Ui.Group g = new Ui.Group(c, T.t("Desbloqueio"), T.t("Usa as digitais e o rosto já cadastrados no celular. O Cofre e as ações de administrador continuam pedindo a senha."))
                .add(Ui.switchRow(c, R.drawable.ic_fingerprint, T.t("Digital"), null, Biometric.on(c, shell.user(), Biometric.STRONG), on -> biometric(p, Biometric.STRONG, on)));
        if (Biometric.supported(c, Biometric.WEAK))
            g.add(Ui.switchRow(c, R.drawable.ic_user, T.t("Reconhecimento facial"), T.t("Se o celular permitir. Não vale logo depois de ligar o sistema"),
                    Biometric.on(c, shell.user(), Biometric.WEAK), on -> biometric(p, Biometric.WEAK, on)));
        return g;
    }

    private void biometric(Page p, String kind, boolean on) {
        if (!on) {
            Biometric.forget(c, shell.user(), kind);
            Session.call(r -> account(p), "bioset", "", kind, "");
            return;
        }
        account(p);  // the switch only looks on after everything was checked
        shell.ask(T.t("Confirme sua senha"), T.t("Qualquer digital ou rosto cadastrado neste celular poderá abrir esta conta."), T.t("Senha"), null, true, T.t("Continuar"), pass ->
                Session.call(ok -> {
                    if (!ok.ok()) {
                        shell.toast(T.t("Senha incorreta"));
                        return;
                    }
                    Biometric.enable(c, shell.user(), kind, T.t("Confirme que é você"), T.t("Cancelar"), (s, token, m) -> {
                        if (s == Biometric.Status.NOT_ENROLLED) {
                            shell.dialog(T.t("Nenhuma digital cadastrada"), T.t("Cadastre uma nas configurações do Android e tente de novo."), null)
                                    .button(T.t("Fechar"), Ui.FLAT, null);
                        } else if (s == Biometric.Status.OK) {
                            Session.call(r -> {
                                if (!r.ok()) Biometric.forget(c, shell.user(), kind);
                                shell.toast(r.ok() ? T.t("Desbloqueio ligado") : r.error());
                                account(p);
                            }, "bioset", pass, kind, token);
                        } else if (m != null) shell.toast(m);
                    });
                }, "unlock", pass));
    }

    // ---------- accounts ----------

    private void accounts(Page reuse) {
        section = null;
        Page p = reuse != null ? reuse : page(T.t("Contas"));
        if (reuse == null) {
            if (shell.isAdmin()) p.action(R.drawable.ic_plus, T.t("Nova conta"), v -> newAccount(p));
            detail(p);
        }
        Session.call(r -> {
            Ui.Group g = new Ui.Group(c, null, T.t("Contas comuns usam os aplicativos e os próprios arquivos, mas não mudam o sistema. Para trocar de conta, bloqueie a tela."));
            for (String[] x : r.rows(2)) {
                boolean del = shell.isAdmin() && !x[0].equals(shell.user());
                g.add(Ui.row(c, R.drawable.ic_user, x[0], x[1].equals("1") ? T.t("Conta administradora") : T.t("Conta comum"),
                        del ? Ui.iconButton(c, R.drawable.ic_trash, T.t("Apagar %s", x[0]), Theme.dim(), v -> deleteAccount(p, x[0])) : null, null));
            }
            p.body(Ui.page(c, g));
        }, "accounts");
    }

    private void newAccount(Page list) {
        EditText name = Ui.entry(c, T.t("Nome de usuário"), false), a = Ui.entry(c, T.t("Senha (mínimo 6 caracteres)"), true), b = Ui.entry(c, T.t("Repita a senha"), true);
        boolean[] admin = {false};
        LinearLayout form = Ui.column(c);
        form.addView(name, Ui.wide(0));
        form.addView(a, Ui.wide(10));
        form.addView(b, Ui.wide(10));
        push(page(T.t("Nova conta")).body(Ui.page(c, form,
                new Ui.Group(c, null, null).add(Ui.switchRow(c, R.drawable.ic_shield, T.t("Administradora"), T.t("Pode instalar, remover e mudar o sistema"), false, on -> admin[0] = on)),
                Ui.button(c, T.t("Criar conta"), Ui.SUGGESTED, v -> {
                    String n = name.getText().toString().trim(), s = a.getText().toString();
                    String bad = !n.matches("[a-z_][a-z0-9_-]{0,30}") ? T.t("Use letras minúsculas sem acento, números, _ ou -, começando por letra.")
                            : s.length() < 6 ? T.t("Use pelo menos 6 caracteres") : !s.equals(b.getText().toString()) ? T.t("As senhas não conferem") : null;
                    if (bad != null) {
                        shell.toast(bad);
                        return;
                    }
                    shell.hideKeyboard();
                    String[] cmd = admin[0] ? new String[] {"useradd", "-w", n} : new String[] {"useradd", n};
                    shell.admin(T.t("Para criar a conta."), false, s + "\n" + s + "\n", r -> {
                        if (r.ok()) {
                            shell.toast(T.t("Conta criada"));
                            pop();
                            accounts(list);
                        } else if (r.status != Session.EACCES) shell.toast(r.error());
                    }, cmd);
                }))));
    }

    private void deleteAccount(Page list, String name) {
        shell.dialog(T.t("Apagar a conta %s?", name), T.t("Todos os arquivos e o cofre dela serão apagados para sempre."), null)
                .button(T.t("Apagar"), Ui.DESTRUCTIVE, () -> shell.admin(T.t("Para apagar a conta."), true, "", r -> {
                    if (r.ok()) {
                        for (String k : new String[] {Biometric.STRONG, Biometric.WEAK}) Biometric.forget(c, name, k);
                        shell.toast(T.t("Conta apagada"));
                    } else if (r.status != Session.EACCES) shell.toast(r.error());
                    accounts(list);
                }, "userdel", "-r", name))
                .button(T.t("Cancelar"), Ui.FLAT, null);
    }

    private void about() {
        section = null;
        Page p = page(T.t("Sobre"));
        detail(p);
        Session.call(r -> {
            DeviceInfo i = new DeviceInfo(c);
            Ui.Group dev = new Ui.Group(c, T.t("Este aparelho"), T.t("Estes dados só aparecem aqui. Nada é gravado nem enviado."));
            info(dev, R.drawable.ic_info, T.t("Aparelho"), Build.MODEL, i::device);
            info(dev, R.drawable.ic_shield, T.t("Android e segurança"), "Android " + Build.VERSION.RELEASE, i::android);
            info(dev, R.drawable.ic_speed, T.t("Processador"), T.t("Modelo, núcleos e frequências"), i::cpu);
            info(dev, R.drawable.ic_palette, T.t("Gráficos"), T.t("Chip gráfico, OpenGL e Vulkan"), i::graphics);
            info(dev, R.drawable.ic_save, T.t("Memória e armazenamento"), T.t("Total, em uso e livre"), i::memory);
            info(dev, R.drawable.ic_fullscreen, T.t("Tela"), T.t("Resolução, taxa de atualização e cores"), i::screen);
            info(dev, R.drawable.ic_battery, T.t("Bateria"), T.t("Carga, saúde e temperatura"), i::battery);
            info(dev, R.drawable.ic_net, T.t("Rede"), T.t("Conexão, endereços e operadora"), i::network);
            info(dev, R.drawable.ic_camera, T.t("Câmeras"), T.t("Resolução, lentes e recursos"), i::cameras);
            info(dev, R.drawable.ic_sensors, T.t("Sensores e recursos"), T.t("NFC, Bluetooth, GPS e outros"), i::sensors);
            // the kernel: the one of the package shield-kernel, or the copy inside the app (and why)
            String[] k = (com.shield.app.ShieldNative.kernel() + "    ").split(" ");
            boolean fresh = k.length > 3 && k[3].equals("novo");
            boolean chosen = k[2].equals("escolhido");  // the backup picked in Shield Boot: the package is not new, it comes back
            String why = reason(k[2]);
            Ui.Group kernel = new Ui.Group(c, T.t("Núcleo"), !fresh ? null : chosen ? T.t("O núcleo do pacote volta ao reiniciar.")
                    : T.t("Um núcleo novo foi instalado. Ele vale depois de reiniciar."))
                    .add(Ui.row(c, R.drawable.ic_package, k[0].equals("pacote") ? T.t("Do pacote shield-kernel") : T.t("Cópia de reserva do app"),
                            k[0].equals("pacote") ? T.t("Versão %s", k[1]) : T.t("Em uso porque: %s", why), null, null));
            // the interface: the one of the package shield-shell, or the copy of the APK (and why)
            String ui = com.shield.app.host.ShellLoader.origin();
            kernel.add(Ui.row(c, R.drawable.ic_grid, ui.equals("pacote") ? T.t("Interface do pacote shield-shell") : T.t("Interface: cópia de reserva do app"),
                    ui.equals("pacote") ? null : T.t("Em uso porque: %s", reason(ui.substring(Math.min(ui.length(), 8)))), null, null));
            if (fresh) kernel.add(Ui.nextRow(c, R.drawable.ic_restart, chosen ? T.t("Reiniciar com o núcleo do pacote") : T.t("Reiniciar para usar o núcleo novo"),
                    null, v -> shell.confirmPower()));
            p.body(Ui.page(c, Ui.status(c, R.drawable.ic_shield, "Shield OS", r.text().trim()), kernel, dev,
                    Ui.button(c, T.t("Desligar ou reiniciar"), Ui.FLAT, v -> shell.confirmPower()),
                    shell.isAdmin() ? Ui.button(c, T.t("Restaurar"), Ui.DESTRUCTIVE, v -> restore()) : null));
        }, "read", "/sys/kernel/version");
    }

    /** Sobre > Restaurar: what goes, then a backup first, then the password; the system is not downloaded again. */
    private void restore() {
        LinearLayout head = Ui.column(c);
        head.setPadding(Ui.dp(4), Ui.dp(8), Ui.dp(4), Ui.dp(4));
        head.addView(Ui.bold(Ui.text(c, T.t("Você deseja restaurar todo o sistema?"), 22, Theme.fg())));
        TextView lead = Ui.text(c, T.t("Você irá perder todos os dados como: conta, fotos e vídeos."), 15, Theme.dim());
        lead.setPadding(0, Ui.dp(8), 0, 0);
        head.addView(lead);
        Ui.Group gone = new Ui.Group(c, T.t("Será apagado"), null);
        Object[][] what = {{R.drawable.ic_users, T.t("Contas e senhas")}, {R.drawable.ic_camera, T.t("Fotos e vídeos")},
                {R.drawable.ic_folder, T.t("Arquivos e documentos")}, {R.drawable.ic_mail, T.t("Emails")}, {R.drawable.ic_lock, T.t("Cofre")},
                {R.drawable.ic_package, T.t("Programas que você instalou")}, {R.drawable.ic_fingerprint, T.t("Digitais cadastradas")},
                {R.drawable.ic_disk, T.t("Discos virtuais")}, {R.drawable.ic_settings, T.t("Ajustes do sistema")}};
        for (Object[] w : what) gone.add(Ui.row(c, (Integer) w[0], (String) w[1], null, null, null));
        push(page(T.t("Restaurar")).body(Ui.page(c, head, gone, Ui.button(c, T.t("Prosseguir"), Ui.SUGGESTED, v -> backupFirst()))));
    }

    /** Before restoring: a backup can be made (it is kept and goes to the first account created afterwards). */
    private void backupFirst() {
        LinearLayout head = Ui.column(c);
        head.setPadding(Ui.dp(4), Ui.dp(8), Ui.dp(4), Ui.dp(4));
        head.addView(Ui.bold(Ui.text(c, T.t("Fazer backup?"), 22, Theme.fg())));
        TextView lead = Ui.text(c, T.t("Faça backup para poder recuperar os seus arquivos após restaurar."), 15, Theme.dim());
        lead.setPadding(0, Ui.dp(8), 0, 0);
        head.addView(lead);
        LinearLayout buttons = new LinearLayout(c);
        TextView backup = Ui.button(c, T.t("Fazer backup"), Ui.SUGGESTED, v -> shell.launch("backup", "restaurar"));  // when done, Shield Transfer sends it out
        TextView go = Ui.button(c, T.t("Prosseguir"), Ui.DESTRUCTIVE, v -> shell.restoreSystem());
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, -2, 1), rp = new LinearLayout.LayoutParams(0, -2, 1);
        rp.setMarginStart(Ui.dp(8));
        buttons.addView(backup, lp);
        buttons.addView(go, rp);
        push(page(T.t("Fazer backup?")).body(Ui.page(c, head, buttons)));
    }

    /** Why the copy of the APK runs, from the code the loader gives. */
    private static String reason(String code) {
        switch (code) {
            case "ausente": return T.t("o pacote ainda não está instalado");
            case "assinatura": return T.t("assinatura inválida");
            case "danificado": return T.t("arquivo danificado");
            case "falhou": return T.t("não terminou de iniciar");
            case "incompativel": return T.t("não combina com este app");
            case "escolhido": return T.t("escolhido no menu");  // Shield Boot > Núcleo de reserva
            default: return code;
        }
    }

    private void info(Ui.Group list, int icon, String title, String sub, Supplier<DeviceInfo.Rows> read) {
        list.add(Ui.nextRow(c, icon, title, sub, v -> {
            Page p = page(title);
            push(p);
            Media.async(() -> {
                DeviceInfo.Rows rows = read.get();
                Media.ui(() -> {
                    List<View> groups = new ArrayList<>();
                    Ui.Group g = null;
                    for (String[] r : rows.all) {
                        if (g == null || r.length == 1) groups.add(g = new Ui.Group(c, r.length == 1 ? r[0] : null, null));
                        if (r.length == 1) continue;
                        LinearLayout row = Ui.row(c, 0, r[0], r[1], null, null);
                        ((TextView) ((LinearLayout) row.getChildAt(0)).getChildAt(1)).setMaxLines(Integer.MAX_VALUE);  // the whole value
                        g.add(row);
                    }
                    p.body(Ui.page(c, groups.toArray(new View[0])));
                });
            });
        }));
    }
}
