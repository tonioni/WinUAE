#!/usr/bin/env python3
"""Cold boot an A3000 with a single RDB disk on the A4092 (requires amitools)."""

import argparse
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import time


def test_boot(root, emulator, kickstart, rom, expect_boot, timeout, commands="", files=()):
    disk = root / "disk.hdf"
    shutil.copyfile(root / "template.hdf", disk)
    seq = root / "startup-sequence"
    seq.write_text(commands + 'Echo >DH0:boot-result "A4092 booted"\n')
    for source, name in [(seq, "S/startup-sequence"), *files]:
        disk_command(disk, "write", source, name)
    cfg = root / "boot.uae"
    cfg.write_text(f"""use_gui=false
kickstart_rom_file={kickstart}
chipset=ecs
chipset_compatible=A3000
cpu_model=68030
fpu_model=68882
cpu_24bit_addressing=false
cpu_speed=max
cachesize=0
chipmem_size=4
a3000mem_size=16
bogomem_size=0
sound_output=none
nr_floppies=1
floppy0=
a4092_rom_file={rom}
hardfile2=rw,:{disk},0,0,0,512,0,,scsi0_a4092
""")
    log = root / "winuae.log"
    marker = ["xdftool", "-r", disk, "open", "part=DH0", "+", "type", "boot-result"]
    env = dict(os.environ, SDL_AUDIODRIVER="dummy", SDL_VIDEODRIVER="dummy")
    with log.open("w") as output:
        proc = subprocess.Popen([emulator, "-f", cfg], cwd=root, env=env,
                                stdout=output, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + timeout
        booted = False
        try:
            while time.monotonic() < deadline:
                if proc.poll() is not None:
                    raise RuntimeError(f"WinUAE exited early: {log.read_text()[-3000:]}")
                result = subprocess.run(marker, capture_output=True, text=True)
                booted = result.returncode == 0 and result.stdout.strip() == "A4092 booted"
                if booted:
                    break
                time.sleep(0.5)
        finally:
            if proc.poll() is None:
                proc.send_signal(signal.SIGINT)
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
    trace = log.read_text()
    for expected in ["MID 49374 (c0de) PID 1", "Adding SCSI HD 'a4092' unit 0",
                     "hardreset, memory cleared"]:
        if expected not in trace:
            raise RuntimeError(f"Missing emulator trace: {expected}")
    if booted != expect_boot:
        details = subprocess.run(["xdftool", "-r", disk, "open", "part=DH0", "+",
                                  "type", "irq-log"], capture_output=True).stdout
        raise RuntimeError(f"{rom}: expected marker={expect_boot}, got {booted}\n"
                           f"{details.decode('latin-1')}\n{trace[-1500:]}")
    print(f"{rom.name}: {'booted DH0' if booted else 'no startup marker'}")


def disk_command(disk, *args):
    return subprocess.check_output(["xdftool", disk, "open", "part=DH0", "+", *args])


def test_flash(root, emulator, kickstart, rom, update, flasher, timeout):
    # Both the firmware and the disk are disposable. Check that the flasher
    # preserves the OEM and factory areas above the 384 KiB boot region.
    seed = root / "flash-test.rom"
    initial = bytearray(rom.read_bytes().ljust(512 * 1024, b'\xff'))
    if len(initial) != 512 * 1024 or update.stat().st_size != 384 * 1024:
        raise ValueError("Expected an A4092 boot ROM and a 384 KiB update")
    initial[0x7d000:0x7f000] = b"\xff" * 8192  # Start with ordinary level-2 interrupts.
    initial[0x60020:0x60024] = initial[0x7ff20:0x7ff24] = b"KEEP"
    seed.write_bytes(initial)
    probe = root / "irq-test"
    subprocess.run(["m68k-amigaos-gcc", "-Os", "-m68030", "-noixemul",
                    Path(__file__).with_name("amiga") / "a4092-irq-test.c",
                    "-o", probe], check=True)
    files = [(probe, "irq-test"), (flasher, "a4092flash")]
    test_boot(root, emulator, kickstart, seed, True, timeout,
              'DH0:irq-test >DH0:irq-log\n'
              'DH0:a4092flash >DH0:write-log -Y -W DH0:update.rom\n'
              'DH0:a4092flash >DH0:nv-log -F "init;osflags=0D;switchflags=FF"\n'
              'DH0:a4092flash >DH0:read-log -Y -R DH0:readback.rom\n',
              [*files, (update, "update.rom")])
    disk = root / "disk.hdf"
    readback = root / "readback.rom"
    disk_command(disk, "read", "readback.rom", readback)
    if readback.read_bytes() != update.read_bytes():
        raise RuntimeError("Guest ROM readback differs from the programmed image")
    print(disk_command(disk, "type", "irq-log").decode("latin-1").strip())

    test_boot(root, emulator, kickstart, seed, True, timeout,
              'DH0:irq-test >DH0:irq-log quick\n'
              'DH0:a4092flash >DH0:nv-log -F "osflags;switchflags"\n'
              'DH0:a4092flash >DH0:read-log -Y -R DH0:readback.rom\n', files)
    fresh = root / "cold-readback.rom"
    disk_command(disk, "read", "readback.rom", fresh)
    settings = disk_command(disk, "type", "nv-log").lower()
    if (fresh.read_bytes() != update.read_bytes() or
            b"osflags=0x0d" not in settings or b"switchflags=0xff" not in settings):
        raise RuntimeError("Cold boot lost the flash update or NVRAM settings")
    print(disk_command(disk, "type", "irq-log").decode("latin-1").strip())
    saved = (root / "flash-test.rom.0.flash").read_bytes()
    if (seed.read_bytes() != initial or saved[0x60000:0x7d000] != initial[0x60000:0x7d000]
            or saved[0x7f000:0x80000] != initial[0x7f000:]):
        raise RuntimeError("The seed, OEM or factory data changed")
    print("Flash update, NVRAM, quick IRQ delivery and autovector fallback passed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--emulator", type=Path, required=True)
    parser.add_argument("--kickstart", type=Path, required=True, help="A3000 Kickstart 3.2 ROM")
    parser.add_argument("--rom", type=Path, required=True, help="working A4092 image")
    parser.add_argument("--bad-rom", type=Path, help="known broken boot-entry image")
    parser.add_argument("--timeout", type=int, default=45, help="seconds per boot")
    parser.add_argument("--flasher", type=Path, help="Amiga a4092flash for the flash and IRQ test")
    parser.add_argument("--update-rom", type=Path, help="384 KiB A4092 ROM to program")
    args = parser.parse_args()
    if bool(args.flasher) != bool(args.update_rom):
        parser.error("--flasher and --update-rom must be supplied together")
    with tempfile.TemporaryDirectory(prefix="a4092-boot-") as temp:
        root = Path(temp)
        disk = root / "template.hdf"
        subprocess.run(["rdbtool", disk, "create", "size=8M", "+", "init", "+",
                        "add", "name=DH0", "dostype=ffs", "bootable=true"], check=True)
        subprocess.run(["xdftool", disk, "open", "part=DH0", "+", "format", "BootTest", "ffs",
                        "+", "makedir", "S"], check=True)
        for rom, expected in [(args.rom, True), (args.bad_rom, False)]:
            if rom:
                seed = root / ("good.rom" if expected else "bad.rom")
                shutil.copyfile(rom, seed)
                test_boot(root, args.emulator.resolve(), args.kickstart.resolve(),
                          seed, expected, args.timeout)
        if args.flasher:
            test_flash(root, args.emulator.resolve(), args.kickstart.resolve(),
                       args.rom, args.update_rom.resolve(strict=True),
                       args.flasher.resolve(strict=True), args.timeout)


if __name__ == "__main__":
    main()
