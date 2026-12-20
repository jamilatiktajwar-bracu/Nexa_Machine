#!/usr/bin/env python3
"""Real qemu-img integration test for Nexa's offline disk lifecycle."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def run(command, env, success=True):
    result = subprocess.run(command, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, check=False)
    if success and result.returncode != 0:
        raise AssertionError(
            f"command failed: {command}\nstdout={result.stdout}\nstderr={result.stderr}"
        )
    if not success and result.returncode == 0:
        raise AssertionError(f"command unexpectedly succeeded: {command}")
    return result


def image_info(qemu_img, image, env, chain=False):
    command = [qemu_img, "info", "--output=json"]
    if chain:
        command.append("--backing-chain")
    command.append(str(image))
    return json.loads(run(command, env).stdout)


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: qemu_img_storage_integration.py NEXA_VM_EXECUTABLE QEMU_IMG")
    nexa_vm = str(Path(sys.argv[1]).resolve())
    qemu_img = str(Path(sys.argv[2]).resolve())
    with tempfile.TemporaryDirectory(prefix="nexa-qemu-img-integration-") as temporary:
        root = Path(temporary)
        home = root / "home"
        iso = root / "placeholder.iso"
        disk = root / "guest.qcow2"
        iso.write_bytes(b"not booted by this storage-only test")
        env = os.environ.copy()
        env["NEXA_VM_HOME"] = str(home)
        env["NEXA_QEMU_IMG"] = qemu_img
        name = "qemu-img-real"
        run([nexa_vm, "create", name, "512", "1", str(iso), str(disk), "1"], env)

        run([nexa_vm, "snapshot", name, "baseline"], env)
        machine_dir = home / "machines"
        snapshots = machine_dir / f"{name}.snapshots"
        baseline = snapshots / "baseline.qcow2"
        config = (machine_dir / f"{name}.nvm").read_text(encoding="utf-8")
        active = Path(next(line.split("=", 1)[1] for line in config.splitlines()
                           if line.startswith("disk_image=")))
        chain = image_info(qemu_img, active, env, chain=True)
        assert len(chain) >= 2, chain
        assert Path(chain[0]["backing-filename"]).resolve() == baseline.resolve(), chain

        run([nexa_vm, "resize", name, "2"], env)
        active_info = image_info(qemu_img, active, env)
        assert active_info["virtual-size"] == 2 * 1024**3, active_info
        run([qemu_img, "check", str(active)], env)

        run([nexa_vm, "restore", name, "baseline"], env)
        config = (machine_dir / f"{name}.nvm").read_text(encoding="utf-8")
        restored = Path(next(line.split("=", 1)[1] for line in config.splitlines()
                             if line.startswith("disk_image=")))
        restored_chain = image_info(qemu_img, restored, env, chain=True)
        assert len(restored_chain) >= 2, restored_chain
        assert Path(restored_chain[0]["backing-filename"]).resolve() == baseline.resolve()
        assert restored_chain[0]["virtual-size"] == 1024**3
        run([qemu_img, "check", str(restored)], env)

        run([nexa_vm, "flatten", name], env)
        config = (machine_dir / f"{name}.nvm").read_text(encoding="utf-8")
        flattened = Path(next(line.split("=", 1)[1] for line in config.splitlines()
                              if line.startswith("disk_image=")))
        flat_info = image_info(qemu_img, flattened, env, chain=True)
        assert len(flat_info) == 1, flat_info
        assert "backing-filename" not in flat_info[0], flat_info
        assert flat_info[0]["virtual-size"] == 1024**3, flat_info
        run([qemu_img, "check", str(flattened)], env)

        snapshots_output = run([nexa_vm, "snapshots", name], env).stdout
        assert "baseline" in snapshots_output
        assert "pre-resize-" in snapshots_output
        assert "pre-restore-" in snapshots_output
        print("Real qemu-img storage integration passed (resize, QCOW2 chain, restore, flatten, check)")


if __name__ == "__main__":
    main()
