#!/usr/bin/env python3
"""End-to-end shell/spawn regression test. Requires qemu-system-i386 and mtools."""
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time

qemu, image, hello, fault, chain, memory, readonly, pthread, background, devices, gui_client = sys.argv[1:]
with tempfile.TemporaryDirectory(prefix="exnihilo-shell-test-") as temp:
    disk = os.path.join(temp, "disk.img")
    shutil.copyfile(image, disk)
    fat = disk + "@@135168"  # FAT_BASE_LBA=264
    for src, dst in ((hello, "::HELLO.ELF"), (hello, "::DIR1/HELLO.ELF"),
                     (fault, "::FAULT.ELF"), (chain, "::CHAIN.ELF"),
                     (memory, "::MEMORY.ELF"), (readonly, "::READONLY.ELF"),
                     (pthread, "::PTHREAD.ELF"),
                     (background, "::BACKGR.ELF"),
                     (devices, "::DEVICES.ELF"),
                     (gui_client, "::GUICLI.ELF")):
        subprocess.run(["mcopy", "-i", fat, src, dst], check=True)
    oversized = os.path.join(temp, "large.elf")
    with open(oversized, "wb") as out:
        out.write(b"x" * 65537)
    subprocess.run(["mcopy", "-i", fat, oversized, "::LARGE.ELF"], check=True)
    proc = subprocess.Popen([qemu, "-m", "32M", "-drive", f"format=raw,file={disk},if=ide",
                             "-display", "none", "-serial", "stdio", "-monitor", "none",
                             "-no-reboot"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT)
    pending = b""
    transcript = b""

    def until_marker(marker):
        global pending, transcript
        deadline = time.monotonic() + 30
        while marker not in pending:
            if time.monotonic() > deadline:
                raise AssertionError(f"timed out waiting for {marker!r}: {pending[-2000:]!r}")
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if ready:
                part = os.read(proc.stdout.fileno(), 65536)
                if not part:
                    raise AssertionError(f"QEMU exited: {pending[-2000:]!r}")
                pending += part
        result, pending = pending.split(marker, 1)
        result += marker
        transcript += result
        return result.decode("ascii", errors="replace").replace("\r", "")

    def until_prompt():
        return until_marker(b"$ ")

    def command(line, expected, forbidden=None):
        proc.stdin.write(line.encode() + b"\n")
        proc.stdin.flush()
        result = until_prompt()
        if expected not in result:
            raise AssertionError(f"{line!r}: expected {expected!r}, got {result!r}")
        if forbidden and forbidden in result:
            raise AssertionError(f"{line!r}: unexpected {forbidden!r} in {result!r}")
        print(f"  [ok] {line}")

    def login_as(username, password):
        proc.stdin.write(b"login\n")
        proc.stdin.flush()
        until_marker(b"login: ")
        proc.stdin.write(username.encode() + b"\n")
        proc.stdin.flush()
        until_marker(b"Password: ")
        proc.stdin.write(password.encode() + b"\n")
        proc.stdin.flush()
        return until_prompt()

    def change_password(old_password, new_password):
        proc.stdin.write(b"passwd\n")
        proc.stdin.flush()
        until_marker(b"Current password: ")
        proc.stdin.write(old_password.encode() + b"\n")
        proc.stdin.flush()
        until_marker(b"New password: ")
        proc.stdin.write(new_password.encode() + b"\n")
        proc.stdin.flush()
        result = until_prompt()
        if "Password changed." not in result:
            raise AssertionError(f"password update failed: {result!r}")

    def wait_output(marker, timeout=20):
        global pending
        target = marker.encode().replace(b"\n", b"\r\n")
        deadline = time.monotonic() + timeout
        while target not in pending and target not in transcript:
            if time.monotonic() > deadline:
                raise AssertionError(f"timed out waiting for {marker!r}: {pending[-2000:]!r}")
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if ready:
                part = os.read(proc.stdout.fileno(), 65536)
                if not part:
                    raise AssertionError(f"QEMU exited before {marker!r}")
                pending += part
        print(f"  [ok] background output: {marker.strip()}")

    try:
        until_marker(b"login: ")
        proc.stdin.write(b"root\n")
        proc.stdin.flush()
        until_marker(b"Password: ")
        proc.stdin.write(b"root\n")
        proc.stdin.flush()
        boot_output = transcript.decode("ascii", errors="replace") + until_prompt()
        for marker in ("[CFS] two equal-weight workers run on one CPU.",
                       "CFS workers were timer-preempted and reaped. [ok]"):
            if marker not in boot_output:
                raise AssertionError(f"CFS scheduler did not complete its boot demo: {marker!r}\n{boot_output[-3000:]!r}")
        command("whoami", "root\n")
        command("devices", "devices smoke test passed\n")
        command("gui &", "[background pid ")
        wait_output("GUI server ready; press ESC to return to shell\n")
        proc.stdin.write(b"guiterm\n")
        proc.stdin.flush()
        wait_output("GUI terminal ready; type help or exit\n")
        proc.stdin.write(b"help\nexit\n")
        proc.stdin.flush()
        until_prompt()
        command("guicli", "GUI client API requests queued\n")
        wait_output("GUI server closed; press ESC to return to shell\n")
        command("echo framebuffer-redirect > /dev/fb0", "",
                "cannot open output file")
        command("dd if=/HELLO.TXT of=/DDOUT.TXT bs=4 count=3",
                "3 records in, 3 records out, 12 bytes copied")
        command("cat /DDOUT.TXT", "hello fat16")
        command("dd if=/dev/zero of=/dev/fb0 bs=4 count=1",
                "1 records in, 1 records out, 4 bytes copied")
        command("cat /etc/PASSWD.TXT", "root:0:0:/ROOT:/SHELL.ELF")
        login_as("user", "user")
        command("whoami", "user\n")
        command("hello user", "child: user\n")
        command("cat /etc/SHADOW.TXT", "No such file")
        command("echo private > /HELLO.TXT", "cannot open output file")
        command("echo home-file > /home/user/test.txt", "test.txt")
        command("cat /home/user/test.txt", "home-file")
        command("chmod 600 /home/user/test.txt", "chmod 600")
        command("chmod 777 /HELLO.TXT", "permission denied")
        change_password("user", "user2")
        login_as("root", "root")
        login_as("user", "user2")
        command("whoami", "user\n")
        login_as("root", "root")
        command("whoami", "root\n")
        command("hello first second", "child: first second\n")
        command("echo $?", "\n42\n")
        command("hello && echo not-run", "child:\n", "\nnot-run\n")
        command("echo $?", "\n42\n")
        command("./hello", "child:\n")
        command("hello.elf again", "child: again\n")
        command("/hello.elf absolute", "child: absolute\n")
        command("chain", "child: chain-argument\n")
        command("echo $?", "\n42\n")
        command("fault", "fault\n")
        command("echo $?", "\n240\n")
        command("memory", "memory syscall checks passed\n")
        command("echo $?", "\n0\n")
        command("ls /", "READONLY.ELF")
        command("ls /", "SHELLGUI.ELF")
        command("/READONLY.ELF", "readonly\n")
        command("readonly", "readonly\n")
        command("echo $?", "\n240\n")
        command("pthread", "pthread create/join/yield and process API checks passed\n")
        command("echo $?", "\n0\n")
        command("backgr 1 &", "[background pid ")
        command("backgr 2 &", "[background pid ")
        command("echo foreground-continues", "foreground-continues\n")
        wait_output("isolated background process 1 completed\n")
        wait_output("isolated background process 2 completed\n")
        command("large", "executable exceeds 64 KiB")
        command("echo $?", "\n126\n")
        command("hello.txt", "invalid or unsupported ELF")
        command("echo $?", "\n126\n")
        command("missing", "command not found")
        command("echo $?", "\n127\n")
        command("cd dir1", "cd dir1\n")
        command("./hello local", "child: local\n")
        command("pwd", "/dir1\n")
        command("hello > nested.txt", "redirection for external programs is not supported")
        command("cat nested.txt", "nested\n")
        for _ in range(20):
            command("/hello.elf repeat", "child: repeat\n")
        command("/hello.elf last", "child: last\n")
        command("echo $?", "\n42\n")
        command("exec missing", "command not found")
        command("echo $?", "\n127\n")

        # exec replaces the interactive shell. The GUI shell starts its own
        # server, handles a command from COM1, and shuts down cleanly on exit.
        proc.stdin.write(b"exec /shellgui\n")
        proc.stdin.flush()
        until_marker(b"shellgui ready; press ESC or type exit to close")
        proc.stdin.write(b"exit\n")
        proc.stdin.flush()
        until_marker(b"shellgui closed")
        until_marker(b"GUI server closed; press ESC to return to shell")
        deadline = time.monotonic() + 0.5
        while time.monotonic() < deadline:
            ready, _, _ = select.select([proc.stdout], [], [], 0.05)
            if ready:
                part = os.read(proc.stdout.fileno(), 65536)
                if part:
                    pending += part
        if b"$ " in pending:
            raise AssertionError(f"exec returned to shell prompt: {pending[-1000:]!r}")
        print("  [ok] exec replaced the shell with shellgui")
    except Exception as exc:
        # Surface the first failing interaction and recent shell transcript as
        # a GitHub annotation; CI log downloads may be unavailable to runners.
        context = transcript[-1200:].decode("ascii", errors="replace")
        message = f"{exc}; recent output: {context}"
        message = message.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")
        print(f"::error file=tests/shell_integration.py,line=1,title=Shell integration failed::{message}",
              flush=True)
        raise
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
