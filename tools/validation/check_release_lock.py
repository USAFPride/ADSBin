"""Offline RC2 lock and installed registry tree verification in the IDF environment."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LOCK_SHA256 = "d085294bc295e4a437da2810a2f3678adbe07670578fc70f35804b8a47e9e473"


def require(condition, reason):
    if not condition:
        raise SystemExit(reason)


def verify(root, build=None):
    raw = (root / "dependencies.lock").read_bytes()
    require(hashlib.sha256(raw).hexdigest() == LOCK_SHA256, "Missing or changed RC2 lock bytes")
    print("RC2 lock SHA-256 verified", flush=True)
    if not build:
        return

    import yaml
    from idf_component_tools.hash_tools.validate import (
        validate_hash_eq_hashdir, validate_hash_eq_hashfile,
    )

    document = yaml.safe_load(raw)
    packages = document["dependencies"]
    require(document["target"] == "esp32p4" and packages["idf"]["version"] == "6.0.3",
            "Unexpected target or SDK")
    project = json.loads((build / "project_description.json").read_bytes())
    require(project["target"] == document["target"], "Build target mismatch")
    paths = dict(zip(project["build_components"], project["build_component_paths"]))
    expected = {name.replace("/", "__") for name in packages if name != "idf"}
    require({name for name in paths if "__" in name} == expected, "Managed set changed")
    require({p.name for p in (root / "managed_components").iterdir() if p.is_dir()} == expected,
            "Unexpected local managed component directories")
    count = 0
    for name, entry in packages.items():
        if name == "idf":
            continue
        key = name.replace("/", "__")
        folder = root / "managed_components" / key
        require(Path(paths[key]).resolve() == folder.resolve(), "Component override " + name)
        validate_hash_eq_hashfile(folder, entry["component_hash"])
        validate_hash_eq_hashdir(folder, entry["component_hash"])
        manifest = json.loads((folder / "CHECKSUMS.json").read_bytes())
        require(manifest["algorithm"] == "sha256", "Unrecognized checksums")
        members = {row["path"] for row in manifest["files"]}
        actual = {p.relative_to(folder).as_posix() for p in folder.rglob("*") if p.is_file()}
        require(actual == members | {"CHECKSUMS.json", ".component_hash"}, "Unexpected files " + name)
        for row in manifest["files"]:
            content = (folder / row["path"]).read_bytes()
            require(len(content) == row["size"] and hashlib.sha256(content).hexdigest() == row["hash"],
                    "Component checksum mismatch " + name)
            count += 1
        print(name, entry["version"], entry["component_hash"], flush=True)
    print("Verified", count, "component files")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("build", nargs="?", type=Path, help="Also verify the resolved build and components")
    verify(ROOT, parser.parse_args().build)
