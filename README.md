# Shield OS

**Shield OS** is an operating system written from scratch in **C, C++ and Java**, focused on **privacy and security**. It runs inside the Android app [**Shield App**](https://github.com/Gustavo1311/ShieldApp), which uses this repository as a git submodule (`os/`).

This repository has the system itself: the kernel, the userland (shell, commands, `spi`, vault, the Véu browser…), the programs delivered as packages, the base file tree and the tools that build the system zip and the `.spi` packages. The Android side (graphical interface, JNI bridge, Android HAL, installer) lives in Shield App.

The interface and the commands are available in Portuguese and English.

## How it works

Android does not let an app boot its own kernel on the hardware. Shield OS is therefore a **userspace OS**: its own kernel (`shieldk`) runs inside the app and provides processes, a file system, users and permissions. The hardware arrives through a hardware abstraction layer (HAL).

```
┌──────────────── Shield App (Java, other repository) ───────────────┐
│ Graphical interface · Terminal · installer · Android HAL · JNI     │
└──────────────────────────────┬─────────────────────────────────────┘
                               │ hal/ interface
┌──────────────────────── Userland (C++) ────────────────────────────┐
│ init · login · shsh (shell) · 70+ commands · spi · vault · fw      │
└──────────────────────────────┬─────────────────────────────────────┘
                               │ system calls (sys_*)
┌──────────────────────── shieldk kernel (C) ────────────────────────┐
│ VFS + jail · rootfs · tmpfs · procfs · devfs · sysfs · processes   │
│ pipes · TTY · users · permissions · audit · firewall · crypto      │
└────────────────────────────────────────────────────────────────────┘
```

## Structure

| Path | Content |
|---|---|
| `kernel/` | Kernel in C: VFS, processes, console, permissions, security, boot |
| `kernel/crypto/` | SHA-256/512, HMAC, PBKDF2, ChaCha20-Poly1305 and Ed25519, written from scratch |
| `userland/` | Userland in C++: shell, commands, `spi`, vault, editor, the Véu browser (`browser.cpp`, `web/`), bridge for Java programs |
| `programs/` | Programs delivered in packages as signed libraries (Véu, Shield GL) |
| `hal/` | HAL for a Linux computer (`hal_host.c`), used by the terminal version and the tests |
| `rootfs/` | Base tree of Shield OS (`/etc`, `/boot`, services) |
| `packages/` | Sources of the `.spi` packages |
| `shield-tools-src/` | Shield Tools and Shield Compiler, from the [ShieldTools](https://github.com/Gustavo1311/ShieldTools) repository (submodule: clone with `--recurse-submodules`) |
| `tools/` | `mkrootfs` (creates the zip), `spi-build` (creates packages on a computer) and build scripts |
| `host/` | Shield OS for a Linux terminal, and the automated tests |

The packages with a window (`packages/*/src`) are compiled against the classes of Shield App, so the full system zip is built from the Shield App repository (`gradle assembleRelease`). Everything else builds and is tested here.

## Build and test (Linux)

Needs `cmake`, a C/C++ compiler, zlib, Java 17 and Python 3.

```bash
git clone --recurse-submodules https://github.com/Gustavo1311/ShieldOS.git
cd ShieldOS
cmake -S host -B build/host && cmake --build build/host -j
ctest --test-dir build/host --output-on-failure
tools/build_rootfs.sh build/shieldos.zip
./build/host/shieldos-host --zip build/shieldos.zip --data shield-data
```

## Java

The `java` package has the Java compiler (ECJ) and the converter to Android (D8):

- `shield-tools` and `shield-compiler` create apps with a window and Terminal commands with the `shield` API.
- `javac`, `java` and `jar` work like the ones of the JDK: `javac Hello.java && java Hello`, `java -cp classes pkg.Main`, `java -jar app.jar`. The bytecode is converted to DEX and runs on the Android runtime (ART), in an isolated process: standard input and output, arguments, threads and the standard library work; the files and the network of Shield OS are reached through the `shield` API.

## Packages and the `.spi` format

```
"SPI1" | version | flags | manifest (key=value) | payload (SAR archive)
       | SHA-256 of everything | Ed25519 public key | Ed25519 signature
```

```ini
name=my-app
version=1.0.0
description=My app
depends=shield-utils
permissions=net,sensors
relocatable=yes
```

### What the system brings instead of the APK

The APK of Shield App only keeps what Android requires (permissions, the loader with the HAL, the installer of
the base system) and backup copies. The rest comes in packages and is updated by `spi upgrade`:

| Package | What | Notes |
|---|---|---|
| `shield-kernel` | the kernel and the userland (`usr/lib/native/shieldkernel-<arch>.so.gz`) | contract in `kernel/include/shield/kernel_abi.h`; applies after restarting; the APK goes back to its copy if it does not start |
| `shield-shell` | the interface: windows, bar, lock screen, programs with a window (`com.shield.app.ui`) | loaded once the kernel runs; the APK keeps a copy (same sources) for the boot screens and for when the package cannot be used; contract in Shield App `host/` |
| `app-settings`, `app-installer` | Settings and Installer | the APK keeps a copy, used if the package is missing |
| `shield-base` | the translations (`/usr/share/shield/i18n/*.tsv`) and the icons of the interface (`/usr/share/shield/icons/*.icon`) | read by the app before login; a package may add `<package>.tsv` and its own icons |

An `.icon` file is a drawing in lines: `viewport 24`, then `stroke <width> <cap> <join> <SVG path>` or
`fill <SVG path>`; it is painted in the color of where it is shown. An app shortcut (`icon=<name>`) can name an
icon of the system that the APK does not have.

Inside Shield OS: `spi keygen`, `sudo spi trust ~/.spi/signing.pub`, `spi build my-app`, `spi install my-app-1.0.0.spi`. The keys of the official packages are created by `tools/create_signing_key.sh` in Shield App.

## Licenses

Each package declares its license in its `manifest`; the texts of third-party parts are in `usr/share/licenses` inside the package.
