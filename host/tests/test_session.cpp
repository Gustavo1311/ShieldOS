// Testa a sessao grafica no nucleo real: identidade, senhas, administracao, cofre e desligamento.
#include "session.h"
#include "zipfile.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <time.h>

extern "C" {
#include "shield/kernel.h"
#include "shield/session.h"
#include "shield/syscall.h"
char g_host_data_dir[4096];
int g_host_raw_tty = 0;
}

static int failures = 0;
static void check(bool ok, const char *name) {
    fprintf(stderr, "%s %s\n", ok ? "ok    " : "FALHOU", name);
    if (!ok) failures++;
}
static std::string out;
static int call(std::vector<std::string> a) {
    out.clear();
    return session_call(a, out);
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    std::string dir = argv[2], err, root = dir + "/rootfs";
    if (system(("rm -rf '" + dir + "' && mkdir -p '" + root + "' '" + dir + "/private'").c_str())) return 1;
    std::vector<ZipEntry> ents;
    if (!zip_read(argv[1], ents, err)) return 1;
    for (auto &e : ents) {
        std::string p = root + "/" + e.name;
        if (e.dir) { mkdir(p.c_str(), 0700); continue; }
        FILE *f = fopen(p.c_str(), "wb");
        if (!f) return 1;
        fwrite(e.data.data(), 1, e.data.size(), f);
        fclose(f);
    }
    snprintf(g_host_data_dir, sizeof g_host_data_dir, "%s/private", dir.c_str());
    kernel_set_gui(1);
    userland_init();
    if (kernel_boot(root.c_str(), g_host_data_dir) != 0) return 1;
    for (int i = 0; i < 300; i++) {
        call({"state"});
        if (out[0] == '1') break;
        usleep(100000);
    }
    check(out[0] == '1', "boot grafico completo, sem login de texto");
    check(call({"read", "/etc/passwd"}) == -EACCES, "sem login nada e acessivel");
    check(call({"admin", "", "", "whoami"}) == -EACCES, "sem login nao ha administracao");
    check(call({"setup", "ana", "segredo1"}) == 0, "cria a primeira conta");
    check(call({"setup", "eva", "segredo2"}) == -EPERM, "segunda conta nao pode ser criada sem login");
    check(call({"login", "ana", "errada"}) < 0, "senha errada recusada");
    check(call({"login", "root", "x"}) < 0, "root nao entra na interface");
    check(call({"login", "ana", "segredo1"}) == 0, "login");
    int other = -1;
    std::thread([&] { std::string o; other = session_call({"read", "/etc/passwd"}, o); }).join();
    check(other == -EACCES, "outra thread nao herda a sessao");
    check(call({"run", "", "whoami"}) == 0 && out == "ana\n", "programas rodam como o usuario");
    check(call({"read", "/etc/shadow"}) == -EACCES, "nao le /etc/shadow");
    check(call({"ls", "/root"}) == -EACCES, "nao entra na pasta do root");
    check(call({"write", "/etc/passwd", "x"}) == -EACCES, "nao altera arquivos do sistema");
    check(call({"write", "/home/ana/a b.txt", "oi"}) == 0 && call({"read", "/home/ana/a b.txt"}) == 0 && out == "oi", "grava e le na pasta pessoal");
    check(call({"unlock", "errada"}) < 0 && call({"unlock", "segredo1"}) == 0, "desbloqueio confere a senha");
    check(call({"admin", "", "", "whoami"}) == -EACCES, "login e desbloqueio nao liberam administracao");
    check(call({"admin", "errada", "", "whoami"}) == -EACCES, "administracao com senha errada falha");
    check(call({"admin", "segredo1", "", "whoami"}) == 0 && out == "root\n", "administracao com senha");
    check(call({"admin", "", "", "privacy", "location", "on"}) == 0, "muda interruptor de privacidade");
    check(call({"read", "/sys/kernel/privacy"}) == 0 && out.find("location=on") != std::string::npos, "interruptor aplicado");
    check(call({"admin", "", "", "useradd", "bia"}) != 0 && call({"admin", "", "segredo3\nsegredo3\n", "useradd", "bia"}) == 0, "senha chega por pipe");
    check(call({"ls", "/home/bia"}) == -EACCES, "nao le a pasta de outra pessoa");
    check(call({"run", "cofre-123\ncofre-123\n", "vault", "init"}) == 0, "cria cofre");
    check(call({"run", "errada\n", "vault", "unlock"}) != 0, "cofre recusa senha errada");
    check(call({"run", "cofre-123\n", "vault", "unlock"}) == 0, "abre cofre");
    check(call({"write", "/home/ana/Vault/s", "segredo"}) == 0, "grava no cofre");
    {
        // arquivos grandes: a interface recebe um descritor, com as permissoes de sempre
        char b[16] = "";
        check(call({"fd", "/home/ana/foto.jpg", "w"}) == 0 && write(atoi(out.c_str()), "imagem", 6) == 6 && close(atoi(out.c_str())) == 0, "grava por descritor");
        check(call({"read", "/home/ana/foto.jpg"}) == 0 && out == "imagem", "arquivo gravado por descritor");
        check(call({"fd", "/home/ana/Vault/s"}) == 0 && read(atoi(out.c_str()), b, 15) == 7 && !strcmp(b, "segredo"), "cofre le por copia na memoria");
        close(atoi(out.c_str()));
        check(call({"fd", "/home/ana/Vault/novo", "w"}) < 0, "cofre nao grava por descritor");
        check(call({"fd", "/etc/shadow"}) == -EACCES && call({"fd", "/etc/passwd", "w"}) == -EACCES && call({"fd", "/dev/zero"}) < 0, "descritor respeita as permissoes");
        check(call({"device", "camera"}) == 0 && call({"device", "microphone"}) == 0, "camera e microfone liberados");
        call({"admin", "", "", "privacy", "camera", "off"});
        check(call({"device", "camera"}) == -EACCES && call({"device", "microphone"}) == 0, "interruptor desliga a camera");
        call({"admin", "", "", "privacy", "camera", "on"});
        check(call({"device", "../home/ana/foto.jpg"}) < 0, "device so aceita os conhecidos");
    }
    check(call({"packages"}) == 0 && out.find("hello-shield") != std::string::npos, "lista pacotes");
    check(call({"commands"}) == 0 && out.find("sysinfo") != std::string::npos, "lista comandos de pacotes");
    {
        // codigo de aplicativo so sai com assinatura valida da chave gravada no APK
        std::string z = argv[1], key, dex = "/usr/lib/apps/calculator.dex";
        FILE *f = fopen((z.substr(0, z.rfind('/')) + "/keys/shield-official.pub").c_str(), "r");
        char k[65] = "";
        if (f && fread(k, 1, 64, f) == 64) key = k;
        if (f) fclose(f);
        check(call({"apps"}) == 0 && out.find("Calculadora") != std::string::npos, "lista aplicativos com janela");
        check(call({"app", "calculator", key}) == 0 && out.find("codigo") != std::string::npos, "codigo assinado e aceito");
        check(call({"app", "calculator", std::string(64, 'a')}) < 0, "outra chave e recusada");
        call({"admin", "segredo1", "", "sh", "-c", "echo troca > " + dex});
        check(call({"app", "calculator", key}) == EPERM * -1, "nem o root troca o codigo de um aplicativo");
    }
    check(call({"term_start"}) == 0 && call({"term_alive"}) == 0, "terminal da sessao");
    console_input("echo term-$(whoami) > ~/t; sleep 500\r", 37);
    sleep(2);
    check(call({"read", "/home/ana/t"}) == 0 && out == "term-ana\n", "terminal ja entra logado");
    check(call({"term_stop"}) == 0 && call({"term_alive"}) == -ESRCH, "terminal fecha");
    call({"ps"});
    check(out.find("sleep") == std::string::npos, "programas do terminal sao encerrados");
    check(call({"run", "segredo1\nnova-senha\nnova-senha\n", "passwd"}) == 0 && call({"unlock", "nova-senha"}) == 0, "troca de senha");
    {
        // digital e rosto: o sistema so confia no codigo guardado para a propria conta
        std::string t1(32, 'a'), t2(32, 'b');
        check(call({"biounlock", "strong", t1}) < 0, "biometria desligada nao abre nada");
        check(call({"bioset", "errada", "strong", t1}) < 0 && call({"biounlock", "strong", t1}) < 0, "ligar a biometria exige a senha");
        check(call({"bioset", "nova-senha", "strong", t1}) == 0 && call({"bioset", "nova-senha", "weak", t2}) == 0, "liga digital e rosto");
        check(call({"biounlock", "strong", t1}) == 0 && call({"biounlock", "weak", t2}) == 0, "biometria desbloqueia");
        check(call({"biounlock", "strong", t2}) < 0 && call({"biounlock", "strong", ""}) < 0 && call({"biounlock", "../1000.strong", t1}) < 0, "codigo errado recusado");
        check(call({"read", "/etc/shield/bio/1000.strong"}) == -EACCES, "codigo guardado so o root le");
        check(call({"accounts"}) == 0 && out == std::string("ana\0" "1\0" "bia\0" "0\0", 12), "lista contas e tipos");
        check(call({"isadmin"}) == 0, "ana administra");
        check(call({"logout"}) == 0 && call({"biologin", "ana", t2}) < 0, "rosto simples nao inicia sessao");
        check(call({"biologin", "bia", t1}) < 0, "codigo de outra conta recusado");
        check(call({"biologin", "ana", t1}) == 0 && call({"run", "", "whoami"}) == 0 && out == "ana\n", "digital inicia a sessao");
        check(call({"bioset", "", "strong", ""}) == 0 && call({"biounlock", "strong", t1}) < 0, "desligar vale na hora");
        // conta comum
        check(call({"login", "bia", "segredo3"}) == 0 && call({"isadmin"}) == -EPERM, "conta comum entra");
        call({"state"});
        check(out.compare(0, 6, std::string("1\0bia\0", 6)) == 0, "ultima conta usada aparece primeiro");
        check(call({"admin", "segredo3", "", "whoami"}) != 0, "conta comum nao administra nem com a propria senha");
        check(call({"admin", "segredo3", "", "spi", "remove", "app-calculator"}) != 0 && call({"run", "", "spi", "remove", "app-calculator"}) != 0
              && call({"exists", "/usr/lib/apps/calculator.dex"}) == 0, "conta comum nao remove aplicativo");
        check(call({"run", "segredo3\n", "sudo", "whoami"}) != 0, "sudo recusa conta comum");
        check(call({"write", "/usr/bin/x", "x"}) < 0 && call({"write", "/etc/profile", "x"}) < 0 && call({"write", "/bin/x", "x"}) < 0, "conta comum nao altera o sistema");
        check(call({"ls", "/home/ana"}) == -EACCES && call({"fd", "/home/ana/foto.jpg"}) == -EACCES, "nao le a pasta nem a foto da administradora");
        call({"write", "/tmp/da-bia", "x"});
        // apagar contas
        check(call({"login", "ana", "nova-senha"}) == 0, "volta para a administradora");
        check(call({"admin", "nova-senha", "", "userdel", "-r", "ana"}) != 0, "unica administradora nao pode ser apagada");
        check(call({"admin", "", "", "userdel", "-r", "bia"}) == 0 && call({"exists", "/home/bia"}) == -ENOENT, "apaga conta e arquivos");
        check(call({"admin", "", "segredo4\nsegredo4\n", "useradd", "leo"}) == 0 && call({"run", "", "id", "leo"}) >= 0, "cria outra conta");
        call({"read", "/etc/passwd"});
        check(out.find("leo:x:1002:") != std::string::npos, "numero de conta apagada nao e reaproveitado");
    }
    time_t t0 = time(nullptr);
    kernel_shutdown(K_POWER_HALT);
    kernel_wait();
    check(time(nullptr) - t0 <= 3, "desligamento nao espera pela sessao");
    struct stat st;
    check(stat((root + "/home/ana/.vault").c_str(), &st) == 0 && st.st_size > 85, "cofre trancado ao desligar");
    check(stat((root + "/home/ana/Vault/s").c_str(), &st) != 0, "conteudo do cofre nunca tocou o disco");
    fprintf(stderr, "\n%d falha(s)\n", failures);
    _exit(failures ? 1 : 0);
}
