#!/usr/bin/env python3
"""Verify release artifacts after GitHub Actions has uploaded and downloaded them."""

from __future__ import annotations

import argparse
import hashlib
import re
import sys
import tarfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from validate_sbom import validate_spdx
from grype_validation import validate_grype_report
from license_inventory import validate_inventory


class IntegrityError(RuntimeError):
    pass


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def read_manifest(directory: Path) -> dict[str, str]:
    manifest = directory / "SHA256SUMS"
    if not manifest.is_file():
        raise IntegrityError(f"Missing checksum manifest: {manifest}")

    entries: dict[str, str] = {}
    for line_number, raw_line in enumerate(
        manifest.read_text(encoding="utf-8-sig").splitlines(), start=1
    ):
        if not raw_line.strip():
            continue
        parts = raw_line.split("  ", 1)
        if len(parts) != 2 or not re.fullmatch(r"[0-9a-fA-F]{64}", parts[0]):
            raise IntegrityError(f"Malformed checksum entry at {manifest}:{line_number}")
        filename = parts[1]
        if Path(filename).name != filename or filename in {".", ".."}:
            raise IntegrityError(f"Unsafe checksum filename at {manifest}:{line_number}")
        if filename in entries:
            raise IntegrityError(f"Duplicate checksum entry for {filename}")
        entries[filename] = parts[0].lower()
    if not entries:
        raise IntegrityError(f"Empty checksum manifest: {manifest}")
    return entries


def verify_manifest(directory: Path, expected_names: set[str]) -> None:
    entries = read_manifest(directory)
    if set(entries) != expected_names:
        missing = sorted(expected_names - set(entries))
        unexpected = sorted(set(entries) - expected_names)
        raise IntegrityError(
            f"{directory.name}: checksum coverage mismatch; "
            f"missing={missing}, unexpected={unexpected}"
        )
    for filename, expected_digest in entries.items():
        artifact = directory / filename
        if not artifact.is_file():
            raise IntegrityError(f"Manifest references missing file: {artifact}")
        actual_digest = sha256_file(artifact)
        if actual_digest != expected_digest:
            raise IntegrityError(f"SHA-256 mismatch: {artifact}")


def zip_names(path: Path) -> list[str]:
    try:
        with zipfile.ZipFile(path) as archive:
            corrupt_member = archive.testzip()
            if corrupt_member is not None:
                raise IntegrityError(f"Corrupt ZIP member {corrupt_member} in {path}")
            return archive.namelist()
    except (OSError, zipfile.BadZipFile) as exc:
        raise IntegrityError(f"Invalid ZIP archive {path}: {exc}") from exc


def verify_desktop(directory: Path, platform: str, commit: str) -> None:
    if not directory.is_dir():
        raise IntegrityError(f"Missing {platform} artifact directory: {directory}")
    build_info = directory / "BUILDINFO.txt"
    if not build_info.is_file():
        raise IntegrityError(f"Missing desktop build metadata: {build_info}")
    metadata = build_info.read_text(encoding="utf-8-sig")
    if f"Commit: {commit}" not in metadata:
        raise IntegrityError(f"{platform} artifact was built from a different commit")
    if f"Platform: {platform}" not in metadata:
        raise IntegrityError(f"{platform} artifact metadata has the wrong platform")

    archives = {
        item.name
        for item in directory.iterdir()
        if item.is_file() and (item.name.endswith(".tar.gz") or item.suffix.lower() == ".zip")
    }
    if not archives:
        raise IntegrityError(f"No distributable archive found for {platform}")
    verify_manifest(directory, archives)

    for filename in sorted(archives):
        archive_path = directory / filename
        if filename.endswith(".tar.gz"):
            try:
                with tarfile.open(archive_path, "r:gz") as archive:
                    names = archive.getnames()
            except (OSError, tarfile.TarError) as exc:
                raise IntegrityError(f"Invalid TAR.GZ archive {archive_path}: {exc}") from exc
            required = {"bin/nexa", "bin/nexa_gui"}
            normalized = {name.rstrip("/").lstrip("./") for name in names}
            # CPack may prefix the install tree with a package directory.
            for item in required:
                if not any(name.endswith("/" + item) or name == item for name in normalized):
                    raise IntegrityError(f"{archive_path} does not contain {item}")
        else:
            names = zip_names(archive_path)
            normalized = [name.lstrip("./") for name in names]
            if platform == "Windows":
                for item in ("bin/nexa.exe", "bin/nexa_gui.exe"):
                    if not any(name.endswith(item) for name in normalized):
                        raise IntegrityError(f"{archive_path} does not contain {item}")
            if platform == "macOS" and filename.endswith(".app.zip"):
                if not any(name.endswith("NexaMachine.app/Contents/Info.plist") for name in normalized):
                    raise IntegrityError("Extracted macOS app archive lacks Info.plist")
                if not any(name.endswith("NexaMachine.app/Contents/MacOS/NexaMachine") for name in normalized):
                    raise IntegrityError("Extracted macOS app archive lacks its executable")


def verify_android(directory: Path) -> None:
    apk = directory / "app-debug.apk"
    verify_manifest(directory, {"app-debug.apk"})
    names = zip_names(apk)
    if "AndroidManifest.xml" not in names:
        raise IntegrityError("Android APK does not contain AndroidManifest.xml")


def verify_ios(directory: Path) -> None:
    archive = directory / "nexa-ios-simulator.zip"
    verify_manifest(directory, {"nexa-ios-simulator.zip"})
    names = zip_names(archive)
    if not any(".app/Info.plist" in name for name in names):
        raise IntegrityError("iOS simulator archive does not contain an app Info.plist")
    results = list(directory.glob("*.xcresult"))
    if len(results) != 1 or not results[0].is_dir():
        raise IntegrityError("iOS artifact is missing its XCTest .xcresult bundle")


def verify_tree(root: Path, commit: str) -> list[str]:
    checks = [
        ("Linux desktop", root / "desktop-linux", "Linux"),
        ("Windows desktop", root / "desktop-windows", "Windows"),
        ("macOS desktop", root / "desktop-macos", "macOS"),
    ]
    completed: list[str] = []
    for label, directory, platform in checks:
        verify_desktop(directory, platform, commit)
        completed.append(label)

    verify_android(root / "android-debug")
    completed.append("Android debug APK")

    verify_ios(root / "ios-simulator")
    completed.append("iOS simulator app and XCTest evidence")

    sbom_directory = root / "source-sbom"
    verify_manifest(
        sbom_directory,
        {
            "NexaMachine.spdx.json",
            "NexaMachine.grype.json",
            "NexaMachine.licenses.json",
        },
    )
    try:
        sbom_summary = validate_spdx(sbom_directory / "NexaMachine.spdx.json")
    except ValueError as exc:
        raise IntegrityError(f"Invalid source SPDX SBOM: {exc}") from exc
    try:
        grype_summary = validate_grype_report(
            sbom_directory / "NexaMachine.grype.json"
        )
    except ValueError as exc:
        raise IntegrityError(f"Invalid Grype report: {exc}") from exc
    try:
        license_summary = validate_inventory(
            sbom_directory / "NexaMachine.licenses.json",
            sbom_summary["packages"],
        )
    except ValueError as exc:
        raise IntegrityError(f"Invalid package license inventory: {exc}") from exc
    completed.append(
        f"Source SPDX SBOM ({sbom_summary['packages']} packages, "
        f"{sbom_summary['files']} files)"
    )
    completed.append(
        f"Grype scan report ({grype_summary['matches']} findings, "
        f"{grype_summary['high']} high, {grype_summary['critical']} critical)"
    )
    completed.append(
        f"License inventory ({license_summary['packages']} packages, "
        f"{license_summary['packagesWithoutDeclaredLicense']} without declared license)"
    )
    return completed


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path("artifacts"))
    parser.add_argument("--commit", required=True)
    args = parser.parse_args()
    try:
        for label in verify_tree(args.root, args.commit):
            print(f"PASS: downloaded {label} artifact integrity")
    except IntegrityError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
