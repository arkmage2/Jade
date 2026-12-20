"""Stage matched release runtimes after all three Siso target builds succeed."""
import csv
import hashlib
import shutil
import struct
import sys
import uuid
from pathlib import Path

import pefile


ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "chromium/src/out"
DIST = ROOT / "dist_modern"
TARGETS = (
    ("ModernShell_x86", "", 0x14C),
    ("ModernShell_x64", "x64", 0x8664),
    ("ModernShell_legacy_x64", "legacy-x64", 0x8664),
)
REQUIRED = (
    "content_shell.exe", "content_shell.pak", "icudtl.dat", "v8_context_snapshot.bin",
    "libEGL.dll", "libGLESv2.dll", "vk_swiftshader.dll", "vk_swiftshader_icd.json",
    "vulkan-1.dll", "crashpad_handler.exe", "D3DCompiler_43.dll",
)
# GN also copies developer DLLs into root_out_dir. The static release
# executables do not use the Visual C++ debug/tool runtime from that directory.
OBSOLETE = {"vcruntime140.dll", "vcruntime140_1.dll", "msvcp140.dll",
            "msvcp140_atomic_wait.dll", "vccorlib140.dll", "wow_helper.exe",
            "snapshot_blob.bin", "d3dcompiler_47.dll"}
SHIMS = {"dwrite.dll", "dwrwp.dll", "dwrwpcrt.dll", "d3d11.dll", "dxgi.dll"}


def machine(path):
    with path.open("rb") as stream:
        if stream.read(2) != b"MZ":
            raise ValueError(f"{path}: missing DOS signature")
        stream.seek(60)
        stream.seek(int.from_bytes(stream.read(4), "little"))
        if stream.read(4) != bytes.fromhex("50 45 00 00"):
            raise ValueError(f"{path}: missing PE signature")
        return int.from_bytes(stream.read(2), "little")


def check_brand(path, expected_version):
    with pefile.PE(str(path), fast_load=True) as image:
        image.parse_data_directories([pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_RESOURCE"]])
        fields = {}
        for group in image.FileInfo:
            for info in group:
                for table in getattr(info, "StringTable", []):
                    fields.update({k.decode(): v.decode() for k, v in table.entries.items()})
        expected = {"ProductName": "Jade", "FileDescription": "Vega Browser Engine",
                    "CompanyName": "Make It Shine Solutions", "OriginalFilename": "vega.exe",
                    "FileVersion": expected_version, "ProductVersion": expected_version,
                    "LegalCopyright": "Make It Shine Solutions (Techvortal.pl) — Licensed under GNU GPL"}
        for key, value in expected.items():
            if fields.get(key) != value:
                raise ValueError(f"{path}: {key} {fields.get(key)!r}, expected {value!r}")
        fixed = image.VS_FIXEDFILEINFO[0]
        for ms, ls in ((fixed.FileVersionMS, fixed.FileVersionLS),
                       (fixed.ProductVersionMS, fixed.ProductVersionLS)):
            if ".".join(map(str, (ms >> 16, ms & 65535, ls >> 16, ls & 65535))) != expected_version:
                raise ValueError(f"{path}: incorrect numeric resource version")
        resources = {e.id: e for e in image.DIRECTORY_ENTRY_RESOURCE.entries}
        groups = {e.id: e for e in resources[14].directory.entries}
        if 128 not in groups:
            raise ValueError(f"{path}: missing IDR_MAINFRAME group icon 128")
        def payload(entry):
            item = entry.directory.entries[0].data.struct
            return image.get_data(item.OffsetToData, item.Size)
        ico = (ROOT / "vega_rebuild_stuff/vega.ico").read_bytes()
        group = payload(groups[128])
        if ico[:6] != group[:6]:
            raise ValueError(f"{path}: unexpected icon count")
        icons = {e.id: e for e in resources[3].directory.entries}
        for n in range(int.from_bytes(ico[4:6], "little")):
            source = 6 + n * 16
            target = 6 + n * 14
            length, offset = struct.unpack_from("<II", ico, source + 8)
            resource_id = int.from_bytes(group[target + 12:target + 14], "little")
            if payload(icons[resource_id]) != ico[offset:offset + length]:
                raise ValueError(f"{path}: different icon image {n}")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inspect_labels():
    labels = {}
    for row in (ROOT / "host/JadeChromiumLocales.tsv").read_text(encoding="utf-8").splitlines():
        locale, key, label = row.split("\t", 2)
        if key in ("Inspect", "Find"):
            labels.setdefault(locale.lower().replace("_", "-"), {})[key] = label
    if "en-us" not in labels:
        raise ValueError("Missing Chromium Inspect translations. Run Build-JadeLocales.py first.")
    return labels


def add_inspect_label(path, labels):
    from grit.format import data_pack
    pack = data_pack.ReadDataPack(str(path))
    locale = path.stem.split("_", 1)[0].lower()
    alias = {"he": "iw", "nb": "no", "fil": "tl"}
    candidates = (locale, alias.get(locale, locale), locale.split("-", 1)[0], "en-us")
    if pack.encoding not in (data_pack.UTF8, data_pack.UTF16):
        raise ValueError(f"{path}: unexpected encoding for locale pack")
    encoding = "utf-8" if pack.encoding == data_pack.UTF8 else "utf-16-le"
    for resource_id, key in ((65000, "Inspect"), (65001, "Find")):
        if resource_id in pack.resources:
            raise ValueError(f"{path}: {key} resource ID is already in use")
        label = next(labels[tag][key] for tag in candidates if key in labels.get(tag, {}))
        pack.resources[resource_id] = label.encode(encoding)
    data_pack.WriteDataPack(pack.resources, str(path), pack.encoding)


def stage():
    sys.path.insert(0, str(ROOT / "chromium/src/tools/grit"))
    labels = inspect_labels()
    parts = dict(line.split("=") for line in (ROOT / "chromium/src/chrome/VERSION").read_text().splitlines())
    version = ".".join(parts[k] for k in ("MAJOR", "MINOR", "BUILD", "PATCH"))
    release = ROOT / "logs/release-staging" / uuid.uuid4().hex
    plans = []
    hashes = []
    for target, subdir, cpu in TARGETS:
        build = OUT / target
        current = DIST / subdir / "vega"
        pending = release / target / "new"
        previous = release / target / "previous"
        files = [(build / n, Path("vega.exe" if n == "content_shell.exe" else n)) for n in REQUIRED]
        extras = []
        if cpu == 0x14C:
            extras.append("wow_helper.exe")  # AMD64 helper for Win32 sandbox on WOW64.
        if target == "ModernShell_x64":
            extras.append("d3dcompiler_47.dll")
        if (build / "snapshot_blob.bin").is_file():
            extras.append("snapshot_blob.bin")
        files.extend((build / n, Path(n)) for n in extras)
        locale_files = sorted((build / "locales").glob("*.pak"))
        if not {"de", "en-US", "pl", "ru"}.issubset({p.stem for p in locale_files}):
            raise ValueError(f"{target}: missing locale packs")
        files.extend((p, Path("locales") / p.name) for p in locale_files)
        check_brand(build / "content_shell.exe", version)
        # Keep user-supplied assets, including optional CDMs and filter lists.
        # Old Win32 wrappers in an AMD64 slot remain intact in the backup.
        supplied = {str(rel).lower() for _, rel in files}
        for path in current.rglob("*"):
            rel = path.relative_to(current)
            if not path.is_file() or str(rel).lower() in supplied or rel.parts[0].lower() == "locales":
                continue
            if len(rel.parts) == 1 and path.name.lower() in OBSOLETE:
                continue
            if len(rel.parts) == 1 and path.name.lower() in SHIMS and machine(path) != cpu:
                print(f"{target}: retain incompatible wrapper in backup: {rel}")
                continue
            if len(rel.parts) == 1 and path.suffix.lower() in {".dll", ".exe"} and path.name.lower() not in SHIMS:
                raise ValueError(f"{target}: cannot identify existing binary {rel}")
            files.append((path, rel))
        if not any(rel == Path("cat_filters.txt") for _, rel in files):
            files.append((ROOT / "host/content_shell/adblock_domains.txt", Path("cat_filters.txt")))
        for source, rel in files:
            if source.suffix.lower() in {".dll", ".exe"} and rel.parent == Path("."):
                expected = 0x8664 if source.name.lower() == "wow_helper.exe" else cpu
                if machine(source) != expected:
                    raise ValueError(f"{target}: machine mismatch in {source}")
            output = pending / rel
            output.parent.mkdir(exist_ok=True, parents=True)
            shutil.copy2(source, output)
            if rel.parent == Path("locales"):
                add_inspect_label(output, labels)
            if output.suffix.lower() in {".dll", ".exe"}:
                sha = digest(output)
                if sha != digest(source):
                    raise IOError(f"Copy verification failed for {output}")
                hashes.append((str((current / rel).relative_to(DIST)), sha))
        for binary in ("ModernIEFrame.dll", "ModernIEFrameBridge.exe"):
            path = current.parent / binary
            if machine(path) != cpu:
                raise ValueError(f"{path}: wrong host architecture")
            hashes.append((str(path.relative_to(DIST)), digest(path)))
        symbols = ROOT / "symbols" / target
        symbols.mkdir(parents=True, exist_ok=True)
        shutil.copy2(build / "content_shell.exe.pdb", symbols / "content_shell.exe.pdb")
        plans.append((current, pending, previous))
    for current, pending, previous in plans:
        if current.resolve() != current or not current.is_relative_to(DIST):
            raise ValueError(f"Unexpected package path: {current}")
        for path in (pending, previous):
            if path.resolve() != path or not path.is_relative_to(release):
                raise ValueError(f"Unexpected backup or staging path: {path}")
    swapped = []
    try:
        for current, pending, previous in plans:
            current.rename(previous)
            swapped.append((current, pending, previous))
            pending.rename(current)
    except OSError:
        for current, pending, previous in reversed(swapped):
            if current.exists():
                current.rename(pending)
            previous.rename(current)
        raise
    with (release / "sha256.csv").open("w", newline="", encoding="utf-8") as stream:
        writer = csv.writer(stream)
        writer.writerow(("Path", "SHA256"))
        writer.writerows(sorted(hashes))
    print("Staged all three architectures. Hashes and original runtimes:", release)


if __name__ == "__main__":
    stage()
