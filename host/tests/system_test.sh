#!/usr/bin/env bash
# System test: creates shieldos.zip, boots Shield OS (host version) and
# runs a script of commands checking security, packages, vault and shell.
# Usage: system_test.sh <shieldos-host> <mkrootfs> <project_root> <work_dir>
set -u
HOST="$1"; MKROOTFS="$2"; ROOT="$3"; WORK="$4"
rm -rf "$WORK"; mkdir -p "$WORK/keys"
mkdir -p "$WORK/dex"; echo codigo > "$WORK/dex/app-calculator.dex"; echo modulo > "$WORK/dex/shield-security.dex"
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/shieldos.zip" "$WORK/keys" "$WORK/dex" 7 2>/dev/null || { echo "mkrootfs failed"; exit 1; }

run() { timeout 120 "$HOST" --zip "$WORK/shieldos.zip" --data "$WORK/data" < "$1" 2>&1 | sed 's/\x1b\[[0-9;?]*[a-zA-Z]//g'; }

cat > "$WORK/boot1.txt" <<'IN'
teste
segredo1
segredo1
teste
segredo1
exit
IN
cat > "$WORK/boot2.txt" <<'IN'
teste
segredo1
echo "R:whoami=$(whoami)"
cat /etc/shadow; echo "R:shadow=$?"
sudo cat /etc/shadow | grep -c pbkdf2-sha256
segredo1
cd /../../..; echo "R:jail=$(pwd)"; cd ~
cat /var/lib/meta.db; echo "R:meta=$?"
sudo sh -c "echo x >> /var/log/audit.log"; echo "R:audit_write=$?"
su -c 'echo "R:su=$(whoami)"'
echo "R:pkgs=$(spi list | wc -l)"
hello-shield | grep -q Ed25519 && echo "R:hello=ok"
motion 2>&1 | grep -q "permissao negada" && echo "R:cap_denied=ok"
location; echo "R:location=$?"
fetch https://example.com; echo "R:fw=$?"
vault init
cofre-teste-1
cofre-teste-1
vault unlock
cofre-teste-1
echo dado-secreto > ~/Vault/a.txt
vault lock
grep -c dado-secreto ~/.vault; echo "R:vault_plain=$?"
vault unlock
cofre-teste-1
echo "R:vault=$(cat ~/Vault/a.txt)"
vault lock
echo "R:arith=$((6*7))"
for i in 1 2 3; do echo -n "$i"; done; echo " R:for"
if [ -d /etc ]; then echo "R:if=ok"; fi
echo abc | tr 2>/dev/null; echo "R:notfound=$?"
mkdir -p p/root/usr/bin && echo "name=t-app" > p/manifest && echo "version=1.0" >> p/manifest
echo 'echo R:tapp=ok' > p/root/usr/bin/t-app && chmod 755 p/root/usr/bin/t-app
spi build p --unsigned > /dev/null
sudo spi install t-app-1.0.spi; echo "R:unsigned=$?"
spi keygen > /dev/null && spi build p > /dev/null && sudo spi trust ~/.spi/signing.pub > /dev/null
sudo spi install t-app-1.0.spi > /dev/null; t-app
spi verify --all --quiet; echo "R:verify=$?"
sudo spi remove hello-shield > /dev/null
echo "R:history=$(grep -c hello-shield /var/log/spi.history)"
sudo spi remove shield-notify > /dev/null 2>&1; echo "R:required=$?"
sudo spi remove shield-usb > /dev/null 2>&1; echo "R:usbrequired=$?"
stat /data/user/teste | grep -q "(0700/" && echo "R:datamode=ok"
ls /data/user > /dev/null 2>&1; echo "R:datalist=$?"
echo x > /data/System/teste/f && echo "R:datawrite=ok"
H=/var/cache/spi/hello-shield-1.0.0.spi
sudo spi install --prefix /opt/hello $H > /dev/null; /opt/hello/bin/hello-shield | grep -q Ed25519 && echo "R:opt=ok"
sudo spi remove hello-shield > /dev/null; ls /opt | grep -q hello; echo "R:optgone=$?"
sudo spi install --prefix "/home/teste/Meus Programas/hello" $H > /dev/null
"/home/teste/Meus Programas/hello/bin/hello-shield" | grep -q Ed25519 && echo "R:homepkg=ok"
mv "Meus Programas" velho; mkdir -p "Meus Programas/hello/bin"; echo 'echo INVADIDO' > "Meus Programas/hello/bin/hello-shield"; chmod 755 "Meus Programas/hello/bin/hello-shield"
"/home/teste/Meus Programas/hello/bin/hello-shield"; echo "R:swap=$?"
sudo spi install --reinstall --prefix /etc/x $H; echo "R:badprefix=$?"
mkdir -p z/sub; echo "conteudo um" > z/a.txt; seq 1 5000 > z/sub/b.txt
zip z.zip z > /dev/null; extract z.zip > /dev/null; cat "z (1)/z/a.txt"
[ "$(sha256sum < z/sub/b.txt)" = "$(sha256sum < "z (1)/z/sub/b.txt")" ] && echo "R:zip=ok"
cp -r ext meu
sudo locale en; cat /nada; man fw | head -1; sudo locale pt; cat /nada
for f in t.tar.gz py.zip; do extract meu/$f > /dev/null; done; cat meu/t/d/oi.txt meu/py/d/oi.txt
for f in slip.zip slip.tar bomba.zip corta.zip mente.zip; do extract meu/$f; echo "R:$f=$?"; done
ls / | grep -q invadiu; echo "R:slip=$?"
sudo disk create d1 64M > /dev/null; lsblk | grep -q "^vda" && echo "R:lsblk=ok"
sudo parted /dev/vda mklabel gpt mkpart dados ext4 1MiB 9MiB mkpart outra fat32 9MiB 100% > /dev/null
echo "R:parts=$(sudo fdisk -l /dev/vda | grep -c "^/dev/vda")"
sudo mkfs.ext4 -L dados /dev/vda1 > /dev/null; blkid /dev/vda1 | grep -q 'LABEL="dados"' && echo "R:blkid=ok"
ls -l /dev/vda1 | grep -q "^b" && echo "R:blk=ok"
sudo mkdir -p /mnt/dados; sudo mount /dev/vda1 /mnt/dados; sudo chown teste /mnt/dados
echo guardado > /mnt/dados/a.txt
seq 1 20000 > /tmp/k; for i in 1 2 3 4 5 6 7 8 9 10; do cat /tmp/k /tmp/k > /tmp/k2 && mv /tmp/k2 /tmp/k; done
cp /tmp/k /mnt/dados/grande.txt 2> /dev/null; echo "R:full=$?"
rm -f /mnt/dados/grande.txt /tmp/k
sudo parted /dev/vda resizepart 1 2MiB > /dev/null 2>&1; echo "R:busyshrink=$?"
sudo umount /mnt/dados; sudo mount /dev/vda1 /mnt/dados; echo "R:kept=$(cat /mnt/dados/a.txt)"
sudo umount /mnt/dados
disk create x 10M > /dev/null 2>&1; echo "R:diskuser=$?"
lsblk | grep -q "disk attach sda" && echo "R:usbidle=ok"
sudo fdisk -l /dev/sda > /dev/null 2>&1; echo "R:usbread=$?"
sudo disk attach sda > /dev/null; echo "R:usbattach=$?"
sudo parted -s /dev/sda mklabel msdos mkpart a fat32 1MiB 40MiB mkpart b fat32 40MiB 100% > /dev/null
sudo mkfs.fat -L PENDRIVE /dev/sda1 | grep -q FAT32 && echo "R:usbfat32=ok"
sudo mkfs -t vfat /dev/sda2 | grep -q FAT16 && echo "R:usbfat16=ok"
blkid /dev/sda1 | grep -q 'LABEL="PENDRIVE"' && echo "R:usbblkid=ok"
sudo mkfs.ext4 /dev/sda2 > /dev/null 2>&1; echo "R:usbext4=$?"
sudo mount /dev/sda1 /mnt > /dev/null 2>&1; echo "R:usbmount=$?"
sudo parted -s /dev/sda mklabel gpt mkpart dados fat32 1MiB 60% mkpart linux ext4 60% 100% > /dev/null
sudo mkfs.vfat -F -L GPTDRIVE /dev/sda1 > /dev/null
echo "R:usbgpt=$(sudo fdisk -l /dev/sda | grep -c "^/dev/sda")"
sudo disk eject sda > /dev/null; lsblk | grep -q "disk attach sda" && echo "R:usbeject=ok"
sudo useradd bia > /dev/null
senha-bia1
senha-bia1
echo "Oi bia, From aqui" | mail -s "Ola" bia; echo "R:mailsend=$?"
echo x | mail -s y ninguem > /dev/null 2>&1; echo "R:mailnouser=$?"
echo x | mail fulano@gmail.com > /dev/null 2>&1; echo "R:mailext=$?"
cat /var/mail/bia > /dev/null 2>&1; echo "R:mailother=$?"
stat /var/mail/bia | grep -q "(0600/" && echo "R:mailmode=ok"
echo "R:mailaudit=$(sudo grep -c event=mail /var/log/audit.log)"
echo "Para mim" | mail -s "Eu" teste; mail | grep -q " Eu" && echo "R:maillist=ok"
mail 1 | grep -q "^Para mim" && echo "R:mailread=ok"
mail -d 1 > /dev/null; mail | grep -q "Nenhum email" && echo "R:maildel=ok"
sudo spi remove hello-shield > /dev/null
exit
IN
cat > "$WORK/boot3.txt" <<'IN'
teste
segredo1
spi info hello-shield > /dev/null; echo "R:gone=$?"
echo "R:calc=$(spi info app-calculator | grep 1.0.9)"
exit
IN
run "$WORK/boot1.txt" > "$WORK/out1.txt"
python3 - "$WORK/data/rootfs/home/teste/ext" <<'PY'
# normal and malicious files for the extract command
import io, os, sys, tarfile, zipfile
d = sys.argv[1]; os.makedirs(d)
def z(name, items, **k):
    with zipfile.ZipFile(f"{d}/{name}", "w", zipfile.ZIP_DEFLATED) as f:
        for n, b in items: f.writestr(n, b)
def t(name, items, mode):
    with tarfile.open(f"{d}/{name}", mode) as f:
        for n, b in items:
            i = tarfile.TarInfo(n); i.size = len(b); f.addfile(i, io.BytesIO(b))
z("py.zip", [("d/oi.txt", b"oi-zip\n")]); t("t.tar.gz", [("./d/oi.txt", b"oi-tar\n")], "w:gz")
z("slip.zip", [("ok.txt", b"x"), ("../../../invadiu", b"x")]); t("slip.tar", [("../../../invadiu", b"x")], "w")
with zipfile.ZipFile(f"{d}/bomba.zip", "w", zipfile.ZIP_DEFLATED) as f:
    for i in range(6): f.writestr(f"{i}", b"\0" * (100 << 20))
good = open(f"{d}/py.zip", "rb").read(); open(f"{d}/corta.zip", "wb").write(good[:60])
z("mente.zip", [("g", b"A" * 100000)]); b = bytearray(open(f"{d}/mente.zip", "rb").read())
p = b.rfind(b"PK\x01\x02"); b[p + 24:p + 28] = (10).to_bytes(4, "little"); open(f"{d}/mente.zip", "wb").write(b)
PY
truncate -s 64M "$WORK/data/private/usb-sda.img"  # plays a pen drive (hal_host.c)
run "$WORK/boot2.txt" > "$WORK/out2.txt"
# simulates the system update: a new version of an app arrives
"$MKROOTFS" "$ROOT/rootfs" "$ROOT/packages" "$WORK/novo.zip" "$WORK/keys" "$WORK/dex" 9 2>/dev/null
python3 -c "import sys,zipfile; open(sys.argv[2],'wb').write(zipfile.ZipFile(sys.argv[1]).read('var/cache/spi/app-calculator-1.0.9.spi'))" "$WORK/novo.zip" "$WORK/data/rootfs/var/cache/spi/app-calculator-1.0.9.spi"
run "$WORK/boot3.txt" > "$WORK/out3.txt"

fail=0
expect() {
  # results start at column zero: otherwise the pattern would match the echo of the command
  local pat="$2"; case "$pat" in R:*) pat="^$pat";; esac
  if grep -q -- "$pat" "$WORK/$1"; then echo "ok     $3"; else echo "FAILED $3 (expected: $2)"; fail=1; fi
}
expect out1.txt "Conta 'teste' criada" "first boot assistant creates the user"
expect out1.txt "pre-instalado hello-shield" "base packages preinstalled on boot"
expect out1.txt "\[ OK \] spid" "init services"
expect out2.txt "R:whoami=teste" "login and shell"
expect out2.txt "R:shadow=1" "regular user cannot read /etc/shadow"
expect out2.txt "^1$" "sudo reads /etc/shadow with PBKDF2 hash"
expect out2.txt "R:jail=/" "path jail"
expect out2.txt "R:meta=1" "meta.db is inaccessible"
expect out2.txt "R:audit_write=1" "audit log is immutable even for root"
expect out2.txt "R:pkgs= *10 *$" "spi list"
expect out2.txt "R:hello=ok" "program from a .spi package"
expect out2.txt "R:cap_denied=ok" "package without permission cannot read sensors"
expect out2.txt "R:location=1" "location off for privacy"
expect out2.txt "R:fw=1" "firewall blocks by default"
expect out2.txt "R:vault_plain=1" "vault stores no plain text"
expect out2.txt "R:vault=dado-secreto" "vault encrypts and decrypts"
expect out2.txt "R:arith=42" "shell arithmetic"
expect out2.txt "123 R:for" "for loop"
expect out2.txt "R:if=ok" "if/then/fi"
expect out2.txt "R:notfound=127" "missing command"
expect out2.txt "R:unsigned=1" "unsigned package refused"
expect out2.txt "R:tapp=ok" "signed and trusted package installed"
expect out2.txt "R:verify=0" "package integrity"
expect out2.txt "R:history=2" "installing and removing go to the update history"
expect out2.txt "R:usbrequired=1" "shield-usb is a part of the system"
expect out2.txt "R:su=root" "su makes an administrator root with their own password"
expect out2.txt "R:required=1" "shield-notify is a part of the system"
expect out2.txt "R:datamode=ok" "only the account sees its folder in /data"
expect out2.txt "R:datalist=1" "/data does not show who has an account"
expect out2.txt "R:datawrite=ok" "the account writes the data of its apps"
expect out2.txt "Shield OS is off" "clean shutdown"
expect out2.txt "R:opt=ok" "package installed in /opt works"
expect out2.txt "R:optgone=1" "removing cleans the chosen folder"
expect out2.txt "R:homepkg=ok" "package installed in the home folder works"
expect out2.txt "R:swap=12[67]" "program replaced in the home folder does not run"
expect out2.txt "R:badprefix=1" "system folder refused"
expect out2.txt "^conteudo um" "zip and extract"
expect out2.txt "R:zip=ok" "identical content after compressing and extracting"
expect out2.txt "^oi-zip" "extracts a zip from another program"
expect out2.txt "^oi-tar" "extracts tar.gz"
expect out2.txt "extract: slip.zip: recusado" "zip that leaves the folder is refused"
expect out2.txt "extract: slip.tar: recusado" "tar that leaves the folder is refused"
expect out2.txt "extract: bomba.zip: arquivo grande demais" "decompression bomb refused"
expect out2.txt "extract: corta.zip: arquivo corrompido" "truncated zip refused"
expect out2.txt "R:mente.zip=1" "zip with a fake size refused"
expect out2.txt "R:slip=1" "nothing written outside the folder"
expect out2.txt "R:lsblk=ok" "a virtual disk shows up in lsblk"
expect out2.txt "R:parts=2" "parted makes a GPT table with two partitions"
expect out2.txt "R:blkid=ok" "mkfs.ext4 sets the label that blkid shows"
expect out2.txt "R:blk=ok" "partitions are block devices in /dev"
expect out2.txt "R:full=1" "a partition does not take more than its size"
expect out2.txt "R:busyshrink=1" "a mounted partition is not resized"
expect out2.txt "R:kept=guardado" "files stay after unmounting and mounting again"
expect out2.txt "R:diskuser=1" "only the administrator creates disks"
expect out2.txt "R:usbidle=ok" "a pen drive with Android shows up in lsblk"
expect out2.txt "R:usbread=0" "root reads the table of a pen drive"
expect out2.txt "R:usbattach=0" "disk attach takes the pen drive"
expect out2.txt "R:usbfat32=ok" "mkfs formats a pen drive partition in FAT32"
expect out2.txt "R:usbfat16=ok" "a small partition gets FAT16"
expect out2.txt "R:usbblkid=ok" "blkid reads the label from the pen drive"
expect out2.txt "R:usbext4=1" "pen drives are formatted only in FAT"
expect out2.txt "R:usbmount=32" "pen drive partitions are not mounted by Shield OS"
expect out2.txt "R:usbgpt=2" "parted writes a GPT table on the pen drive"
expect out2.txt "R:usbeject=ok" "disk eject gives the pen drive back"
expect out2.txt "R:mailsend=0" "local mail is delivered to another account"
expect out2.txt "R:mailnouser=1" "mail to an account that does not exist is refused"
expect out2.txt "R:mailext=1" "the mail command sends only to local accounts"
expect out2.txt "R:mailother=1" "nobody reads the mailbox of another account"
expect out2.txt "R:mailmode=ok" "the mailbox is only for its owner"
expect out2.txt "R:mailaudit=[1-9]" "deliveries go to the audit log"
expect out2.txt "R:maillist=ok" "mail lists the mailbox"
expect out2.txt "R:mailread=ok" "mail N reads an email"
expect out2.txt "R:maildel=ok" "mail -d erases an email"
expect out2.txt "cat: /nada: no such file or directory" "commands in English"
expect out2.txt "cat: /nada: arquivo ou diretorio inexistente" "commands in Portuguese"
expect out2.txt "OUTGOING FIREWALL" "manual in English"
expect out3.txt "R:gone=1" "removed package does not come back on the next boot"
expect out3.txt "R:calc=.*1.0.9" "base package is updated"
# the drive really has what was written: GPT with both headers and their checksums, FAT32 in the first partition
python3 - "$WORK/data/private/usb-sda.img" <<'PY' && echo "ok     the pen drive image has a valid GPT and FAT32" || { echo "FAILED the pen drive image has a valid GPT and FAT32"; fail=1; }
import struct, sys, zlib
f = open(sys.argv[1], "rb").read()
n = len(f) // 512
def header(lba):
    h = f[lba * 512:(lba + 1) * 512]
    assert h[:8] == b"EFI PART", "signature"
    hs, crc = struct.unpack("<II", h[12:20])
    c = bytearray(h[:hs]); c[16:20] = bytes(4)
    assert zlib.crc32(bytes(c)) == crc, "header crc"
    at, count, size, ecrc = struct.unpack("<QIII", h[72:92])
    e = f[at * 512:at * 512 + count * size]
    assert zlib.crc32(e) == ecrc, "entries crc"
    return e
e1, e2 = header(1), header(n - 1)
assert e1 == e2 and f[450] == 0xEE, "copies and protective MBR"
first, last = struct.unpack("<QQ", e1[32:48])
b = f[first * 512:first * 512 + 512]
assert b[82:87] == b"FAT32" and b[71:79] == b"GPTDRIVE" and b[510:512] == b"\x55\xaa", "FAT32 boot sector"
assert struct.unpack("<I", b[28:32])[0] == first, "hidden sectors"
fat = f[(first + 32) * 512:(first + 32) * 512 + 12]
assert struct.unpack("<III", fat) == (0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF), "FAT"
PY
if [ $fail -ne 0 ]; then echo "--- output ---"; tail -80 "$WORK/out2.txt"; fi
exit $fail
