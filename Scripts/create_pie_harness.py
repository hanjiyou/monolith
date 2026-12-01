#!/usr/bin/env python3
"""Materialize the checked-in independent UE harness; no build, launch or shared-engine edit."""
from pathlib import Path
import argparse
import json
import os
import shutil
import subprocess

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("destination", type=Path)
    parser.add_argument("--resume", action="store_true", help="Resume only an unchanged, partially materialized template")
    args = parser.parse_args()
    plugin = Path(__file__).resolve().parent.parent
    destination = args.destination.resolve()
    if destination.exists() and not args.resume:
        raise SystemExit("Destination already exists; choose a fresh isolated directory")
    if destination.is_relative_to(plugin):
        raise SystemExit("Harness must be outside the plugin to avoid recursive plugin scans")
    # UBT treats a plugin's Tests directory as test-module rules; keep a full
    # project template elsewhere so its Target/Build.cs files are not compiled twice.
    template = plugin / "Templates" / "PIEHarness"
    if destination.exists():
        for source in template.rglob("*"):
            output = destination / source.relative_to(template)
            if source.is_file() and output.exists() and (not output.is_file() or source.read_bytes() != output.read_bytes()):
                raise SystemExit("Partially materialized template changed; refusing to overwrite it")
        for source in template.rglob("*"):
            output = destination / source.relative_to(template)
            if source.is_file() and not output.exists():
                output.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(source, output)
    else:
        shutil.copytree(template, destination)
    plugins = destination / "Plugins"
    plugins.mkdir(exist_ok=True)
    link = plugins / "Monolith"
    if link.exists():
        if link.resolve() != plugin:
            raise SystemExit("Existing plugin link has a different source")
    elif os.name == "nt":
        for path in (link, plugin):
            if any(c in str(path) for c in "'\"&|<>%^!\r\n"):
                raise SystemExit("Unsupported command characters in junction path")
        subprocess.run(["powershell.exe", "-NoProfile", "-Command", f"New-Item -ItemType Junction -Path '{link}' -Target '{plugin}' | Out-Null"], check=True)
    else:
        link.symlink_to(plugin, target_is_directory=True)
    print(json.dumps({"project":str(destination / "PIEHarness.uproject"),"plugin":str(plugin),"port":19358,"build_started":False}))

if __name__ == "__main__":
    main()
