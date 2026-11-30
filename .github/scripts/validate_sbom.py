#!/usr/bin/env python3
"""Shared validation for SPDX 2.x JSON software bills of materials."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any


def validate_spdx(path: Path) -> dict[str, int | str]:
    try:
        document: Any = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise ValueError(f"Cannot read SPDX JSON document {path}: {exc}") from exc

    if not isinstance(document, dict):
        raise ValueError("SPDX document root must be a JSON object")
    if document.get("spdxVersion") not in {"SPDX-2.2", "SPDX-2.3"}:
        raise ValueError("SPDX version must be SPDX-2.2 or SPDX-2.3")
    if document.get("dataLicense") != "CC0-1.0":
        raise ValueError("SPDX dataLicense must be CC0-1.0")
    if document.get("SPDXID") != "SPDXRef-DOCUMENT":
        raise ValueError("SPDX document identifier must be SPDXRef-DOCUMENT")
    for key in ("name", "documentNamespace"):
        if not isinstance(document.get(key), str) or not document[key].strip():
            raise ValueError(f"SPDX document is missing a valid {key}")

    creation = document.get("creationInfo")
    if not isinstance(creation, dict) or not isinstance(creation.get("creators"), list):
        raise ValueError("SPDX document is missing creationInfo.creators")
    if not creation["creators"] or not all(
        isinstance(item, str) and item.strip() for item in creation["creators"]
    ):
        raise ValueError("SPDX creationInfo.creators must contain non-empty strings")

    package_records = document.get("packages", [])
    file_records = document.get("files", [])
    if not isinstance(package_records, list) or not isinstance(file_records, list):
        raise ValueError("SPDX packages and files fields must be arrays")

    identifiers: set[str] = set()
    for kind, records in (("package", package_records), ("file", file_records)):
        for index, record in enumerate(records):
            if not isinstance(record, dict):
                raise ValueError(f"SPDX {kind} entry {index} must be an object")
            identifier = record.get("SPDXID")
            name = record.get("name") if kind == "package" else record.get("fileName")
            if not isinstance(identifier, str) or not identifier.startswith("SPDXRef-"):
                raise ValueError(f"SPDX {kind} entry {index} has an invalid SPDXID")
            if not isinstance(name, str) or not name.strip():
                raise ValueError(f"SPDX {kind} entry {index} has no name")
            if identifier in identifiers:
                raise ValueError(f"Duplicate SPDX identifier: {identifier}")
            identifiers.add(identifier)

    relationships = document.get("relationships", [])
    if not isinstance(relationships, list):
        raise ValueError("SPDX relationships field must be an array")
    for index, relationship in enumerate(relationships):
        if not isinstance(relationship, dict):
            raise ValueError(f"SPDX relationship {index} must be an object")
        for key in ("spdxElementId", "relationshipType", "relatedSpdxElement"):
            if not isinstance(relationship.get(key), str) or not relationship[key].strip():
                raise ValueError(f"SPDX relationship {index} is missing {key}")

    return {
        "spdxVersion": document["spdxVersion"],
        "packages": len(package_records),
        "files": len(file_records),
        "relationships": len(relationships),
    }


def main() -> int:
    import argparse
    import sys

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("document", type=Path)
    args = parser.parse_args()
    try:
        summary = validate_spdx(args.document)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1
    print(
        "PASS: SPDX document "
        f"{summary['spdxVersion']}; packages={summary['packages']}; "
        f"files={summary['files']}; relationships={summary['relationships']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
