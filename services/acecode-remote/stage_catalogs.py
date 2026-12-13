"""Copy public package bytes only into a fresh dotnet publish directory."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def read_json(path):
    return json.loads(path.read_bytes())


def copy_checked(source, destination, metadata):
    data = source.read_bytes()
    if len(data) != metadata["bytes"] or hashlib.sha256(data).hexdigest() != metadata["sha256"]:
        raise ValueError(f"Size or digest mismatch for {source}")
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)


def stage_builtin(source, destination):
    for name in ("catalog.json", "catalog-v2.json"):
        manifest = read_json(source / name)
        for theme in manifest["themes"]:
            for asset in ("package", "thumbnail"):
                item = theme[asset]
                path = item["path"]
                if not re.fullmatch(r"[a-z0-9-]+/[0-9]+\.[0-9]+\.[0-9]+/(theme\.zip|thumbnail\.png)", path):
                    raise ValueError(f"Unexpected theme resource {path}")
                copy_checked(source / path, destination / path, item)
        (destination / name).write_bytes((source / name).read_bytes())
        print(name, len(manifest["themes"]))


def stage_workshop(source, destination, kind, date_field):
    public = []
    for path in source.glob("*/record.json"):
        item = read_json(path)
        if item["status"] != "approved":
            continue
        key = item["key"]
        if not re.fullmatch("[a-f0-9]{64}", key) or key != path.parent.name or key != item["sha256"]:
            raise ValueError(f"Invalid content address for {path}")
        public.append((item[date_field], key, item))
    if not public:
        raise ValueError(f"No public {kind} packages found")
    # The workshop imports in filename order and offers the latest plugin per name.
    for number, (_, key, item) in enumerate(sorted(public)):
        copy_checked(source / key / f"{kind}.zip", destination / f"{number:05}-{key}.zip", item)
    print(kind, len(public))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("builtins", "themes", "plugins", "publish"):
        parser.add_argument("--" + arg, type=Path, required=True)
    args = parser.parse_args()
    if not (args.publish / "Acecode.Remote.dll").is_file():
        parser.error("Publish Acecode.Remote first")
    for folder in ("themes", "bundled-themes", "bundled-plugins"):
        if (args.publish / folder).exists():
            parser.error("Use a fresh publish directory to avoid stale or withdrawn packages")
    stage_builtin(args.builtins, args.publish / "themes")
    stage_workshop(args.themes, args.publish / "bundled-themes", "theme", "uploaded_at")
    stage_workshop(args.plugins, args.publish / "bundled-plugins", "plugin", "imported_at")
