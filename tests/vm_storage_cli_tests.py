#!/usr/bin/env python3
"""Black-box tests for Nexa's stopped-VM virtual disk management commands."""
import fcntl
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("usage: vm_storage_cli_tests.py NEXA_VM_EXECUTABLE")
    executable = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="nexa-vm-storage-") as temporary:
        root = Path(temporary)
        home = root / "home"
        iso = root / "boot.iso"
        disk = root / "guest.qcow2"
        iso.write_bytes(b"fake ISO")
        fake_qemu_img = root / "fake-qemu-img.py"
        fake_qemu_img.write_text(
            """#!/usr/bin/env python3
import json, os, pathlib, sys
args = sys.argv[1:]
with open(os.environ["NEXA_FAKE_QEMU_IMG_LOG"], "a", encoding="utf-8") as log:
    log.write(json.dumps(args) + "\\\\n")
if not args:
    sys.exit(2)
command = args[0]
def size_of(path):
    sidecar = pathlib.Path(str(path) + ".size")
    return int(sidecar.read_text()) if sidecar.exists() else 1073741824
def store_size(path, value):
    pathlib.Path(str(path) + ".size").write_text(str(value))
if command == "create":
    if "-b" in args:
        backing = args[args.index("-b") + 1]
        destination = args[-1]
        pathlib.Path(destination).touch()
        store_size(destination, size_of(backing))
        pathlib.Path(str(destination) + ".backing").write_text(backing)
    else:
        destination = args[-2]
        size = int(args[-1][:-1])
        pathlib.Path(destination).touch()
        store_size(destination, size)
elif command == "convert":
    source, destination = args[-2], args[-1]
    pathlib.Path(destination).touch()
    store_size(destination, size_of(source))
elif command == "resize":
    store_size(args[-2], int(args[-1][:-1]))
elif command == "info":
    image = args[-1]
    result = {"filename": image, "format": "qcow2", "virtual-size": size_of(image)}
    backing = pathlib.Path(str(image) + ".backing")
    if backing.exists():
        result["backing-filename"] = backing.read_text()
    print(json.dumps([result]))
else:
    sys.exit(2)
""",
            encoding="utf-8",
        )
        fake_qemu_img.chmod(0o700)
        env = os.environ.copy()
        env["NEXA_VM_HOME"] = str(home)
        env["NEXA_QEMU_IMG"] = str(fake_qemu_img)
        env["NEXA_FAKE_QEMU_IMG_LOG"] = str(root / "qemu-img.log")

        def run(*arguments: str, success: bool = True) -> subprocess.CompletedProcess:
            result = subprocess.run(
                [executable, *arguments],
                env=env,
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                check=False,
            )
            if success and result.returncode != 0:
                raise AssertionError(
                    f"command failed: {arguments}\\nstdout={result.stdout}\\nstderr={result.stderr}"
                )
            if not success and result.returncode == 0:
                raise AssertionError(f"command unexpectedly succeeded: {arguments}")
            return result

        name = "storage-test"
        run("create", name, "512", "1", str(iso), str(disk), "1")
        machine_dir = home / "machines"
        config_path = machine_dir / f"{name}.nvm"
        assert config_path.is_file()
        assert "disk_format=qcow2" in config_path.read_text(encoding="utf-8")
        assert disk.is_file()

        run("snapshot", name, "baseline")
        snapshot_dir = machine_dir / f"{name}.snapshots"
        baseline = snapshot_dir / "baseline.qcow2"
        assert baseline.is_file()
        assert stat.S_IMODE(baseline.stat().st_mode) == 0o400
        config = config_path.read_text(encoding="utf-8")
        active_overlay = Path(next(line.split("=", 1)[1] for line in config.splitlines()
                                   if line.startswith("disk_image=")))
        assert active_overlay.is_file()
        assert active_overlay.with_name(active_overlay.name + ".backing").read_text() == str(baseline)

        info = run("disk-info", name)
        assert "virtual-size" in info.stdout
        run("resize", name, "2")
        config = config_path.read_text(encoding="utf-8")
        assert "disk_bytes=2147483648" in config
        assert any(snapshot_dir.glob("pre-resize-*.qcow2"))
        run("resize", name, "1", success=False)

        run("restore", name, "baseline")
        config = config_path.read_text(encoding="utf-8")
        restored_overlay = Path(next(line.split("=", 1)[1] for line in config.splitlines()
                                     if line.startswith("disk_image=")))
        assert restored_overlay.is_file()
        assert restored_overlay.with_name(restored_overlay.name + ".backing").read_text() == str(baseline)
        assert any(snapshot_dir.glob("pre-restore-*.qcow2"))
        run("restore", name, "does-not-exist", success=False)

        run("flatten", name)
        flattened_config = config_path.read_text(encoding="utf-8")
        flattened_disk = Path(next(line.split("=", 1)[1] for line in flattened_config.splitlines()
                                   if line.startswith("disk_image=")))
        assert flattened_disk.is_file()
        assert not flattened_disk.with_name(flattened_disk.name + ".backing").exists()
        assert "disk_format=qcow2" in flattened_config
        snapshots = run("snapshots", name).stdout
        assert "baseline" in snapshots and "pre-resize-" in snapshots and "pre-restore-" in snapshots
        run("snapshot", name, "baseline", success=False)

        lock_path = machine_dir / f"{name}.service.lock"
        with lock_path.open("a+") as lock_file:
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
            run("snapshot", name, "must-be-blocked", success=False)
            fcntl.flock(lock_file.fileno(), fcntl.LOCK_UN)

        invocations = Path(env["NEXA_FAKE_QEMU_IMG_LOG"]).read_text(encoding="utf-8")
        assert '"convert"' in invocations and '"create"' in invocations
        assert '"resize"' in invocations and '"--backing-chain"' in invocations
        print("VM storage CLI tests passed (resize, backing overlay, flatten, snapshots, restore, locking)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
