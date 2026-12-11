#!/usr/bin/env python3
"""End-to-end shell/spawn regression test. Requires qemu-system-i386 and mtools."""
import os
import select
import shutil
import subprocess
import sys
import tempfile
import time

qemu, image, hello, fault, chain, memory, readonly, pthread = sys.argv[1:]
with tempfile.TemporaryDirectory(prefix="exnihilo-shell-test-") as temp:
    disk = os.path.join(temp, "disk.img")
    shutil.copyfile(image, disk)
    fat = disk + "@@65536"  # FAT_BASE_LBA=128
    for src, dst in ((hello, "::HELLO.ELF"), (hello, "::DIR1/HELLO.ELF"),
                     (fault, "::FAULT.ELF"), (chain, "::CHAIN.ELF"),
                     (memory, "::MEMORY.ELF"), (readonly, "::READONLY.ELF"),
                     (pthread, "::PTHREAD.ELF")):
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

    def until_prompt():
        global pending
        deadline = time.monotonic() + 30
        while b"$ " not in pending:
            if time.monotonic() > deadline:
                raise AssertionError(f"timed out waiting for prompt: {pending[-2000:]!r}")
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if ready:
                part = os.read(proc.stdout.fileno(), 65536)
                if not part:
                    raise AssertionError(f"QEMU exited: {pending[-2000:]!r}")
                pending += part
        result, pending = pending.split(b"$ ", 1)
        return result.decode("ascii", errors="replace").replace("\r", "")

    def command(line, expected, forbidden=None):
        proc.stdin.write(line.encode() + b"\n")
        proc.stdin.flush()
        result = until_prompt()
        if expected not in result:
            raise AssertionError(f"{line!r}: expected {expected!r}, got {result!r}")
        if forbidden and forbidden in result:
            raise AssertionError(f"{line!r}: unexpected {forbidden!r} in {result!r}")
        print(f"  [ok] {line}")

    try:
        boot_output = until_prompt()
        for marker in ("[CFS] two equal-weight workers run on one CPU.",
                       "CFS workers were timer-preempted and reaped. [ok]"):
            if marker not in boot_output:
                raise AssertionError(f"CFS scheduler did not complete its boot demo: {marker!r}\n{boot_output[-3000:]!r}")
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
        command("readonly", "readonly\n")
        command("echo $?", "\n240\n")
        command("pthread", "pthread create/join/yield and process API checks passed\n")
        command("echo $?", "\n0\n")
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
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()
