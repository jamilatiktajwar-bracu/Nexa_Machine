#!/usr/bin/env python3
"""Build and validate a deterministic package-license inventory from SPDX JSON."""

from __future__ import annotations

import argparse
import json
import sys
from collections import Counter
from pathlib import Path
from typing import Any


SCHEMA = "nexa-license-inventory-1"
NO_ASSERTION = "NOASSERTION"


def _text(value: Any, field: str, *, fallback: str = NO_ASSERTION) -> str:
    if value is None:
        return fallback
    if not isinstance(value, str) or not value.strip():
        raise ValueError(f"SPDX package field {field} must be a non-empty string")
    return value.strip()


def build_inventory(sbom_path: Path) -> dict[str, Any]:
    try:
        document = json.loads(sbom_path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Cannot read SPDX SBOM {sbom_path}: {exc}") from exc
    if not isinstance(document, dict):
        raise ValueError("SPDX SBOM root must be an object")
    packages = document.get("packages")
    if not isinstance(packages, list):
        raise ValueError("SPDX SBOM packages field must be an array")

    rows: list[dict[str, str]] = []
    seen: set[str] = set()
    for index, package in enumerate(packages):
        if not isinstance(package, dict):
            raise ValueError(f"SPDX package {index} must be an object")
        spdx_id = _text(package.get("SPDXID"), "SPDXID", fallback="")
        name = _text(package.get("name"), "name", fallback="")
        if not spdx_id.startswith("SPDXRef-"):
            raise ValueError(f"SPDX package {index} has an invalid SPDXID")
        if spdx_id in seen:
            raise ValueError(f"Duplicate SPDX package identifier: {spdx_id}")
        seen.add(spdx_id)
        rows.append(
            {
                "SPDXID": spdx_id,
                "name": name,
                "versionInfo": _text(package.get("versionInfo"), "versionInfo"),
                "supplier": _text(package.get("supplier"), "supplier"),
                "downloadLocation": _text(
                    package.get("downloadLocation"), "downloadLocation"
                ),
                "licenseDeclared": _text(
                    package.get("licenseDeclared"), "licenseDeclared"
                ),
                "licenseConcluded": _text(
                    package.get("licenseConcluded"), "licenseConcluded"
                ),
            }
        )
    rows.sort(key=lambda item: (item["name"].casefold(), item["SPDXID"]))

    license_counts = Counter(item["licenseDeclared"] for item in rows)
    no_assertion = sum(
        item["licenseDeclared"] == NO_ASSERTION for item in rows
    )
    return {
        "schema": SCHEMA,
        "spdxVersion": _text(document.get("spdxVersion"), "spdxVersion", fallback=""),
        "documentNamespace": _text(
            document.get("documentNamespace"), "documentNamespace", fallback=""
        ),
        "packageCount": len(rows),
        "packagesWithoutDeclaredLicense": no_assertion,
        "declaredLicenseCounts": dict(sorted(license_counts.items())),
        "packages": rows,
    }


def validate_inventory(path: Path, expected_package_count: int | None = None) -> dict[str, Any]:
    try:
        inventory = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Cannot read license inventory {path}: {exc}") from exc
    if not isinstance(inventory, dict) or inventory.get("schema") != SCHEMA:
        raise ValueError(f"License inventory schema must be {SCHEMA}")
    packages = inventory.get("packages")
    count = inventory.get("packageCount")
    if not isinstance(packages, list) or not isinstance(count, int) or count != len(packages):
        raise ValueError("License inventory packageCount does not match package rows")
    if expected_package_count is not None and count != expected_package_count:
        raise ValueError("License inventory package count does not match source SBOM")
    ids: set[str] = set()
    license_counts: Counter[str] = Counter()
    no_assertion = 0
    for index, package in enumerate(packages):
        if not isinstance(package, dict):
            raise ValueError(f"License inventory package {index} must be an object")
        for field in (
            "SPDXID", "name", "versionInfo", "supplier", "downloadLocation",
            "licenseDeclared", "licenseConcluded",
        ):
            if not isinstance(package.get(field), str) or not package[field].strip():
                raise ValueError(f"License inventory package {index} has invalid {field}")
        identifier = package["SPDXID"]
        if not identifier.startswith("SPDXRef-") or identifier in ids:
            raise ValueError(f"Invalid or duplicate license package ID: {identifier}")
        ids.add(identifier)
        license_counts[package["licenseDeclared"]] += 1
        no_assertion += package["licenseDeclared"] == NO_ASSERTION

    summary = inventory.get("declaredLicenseCounts")
    expected_summary = dict(sorted(license_counts.items()))
    if summary != expected_summary:
        raise ValueError("declaredLicenseCounts does not match package rows")
    if inventory.get("packagesWithoutDeclaredLicense") != no_assertion:
        raise ValueError("packagesWithoutDeclaredLicense does not match package rows")
    for field in ("spdxVersion", "documentNamespace"):
        if not isinstance(inventory.get(field), str) or not inventory[field].strip():
            raise ValueError(f"License inventory is missing {field}")
    return {
        "packages": count,
        "distinctDeclaredLicenses": len(license_counts),
        "packagesWithoutDeclaredLicense": no_assertion,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("sbom", type=Path, help="Input SPDX JSON document")
    parser.add_argument("--output", type=Path, required=True, help="Output inventory JSON")
    args = parser.parse_args()
    try:
        inventory = build_inventory(args.sbom)
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(
            json.dumps(inventory, indent=2, sort_keys=True) + "\n",
            encoding="utf-8",
        )
        summary = validate_inventory(args.output, inventory["packageCount"])
    except (OSError, ValueError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        "PASS: license inventory generated; "
        f"packages={summary['packages']}, "
        f"distinct licenses={summary['distinctDeclaredLicenses']}, "
        f"no declared license={summary['packagesWithoutDeclaredLicense']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
