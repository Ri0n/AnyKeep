#!/usr/bin/env python3
"""Inspect the Android APK's native payload and reject unsafe size regressions.

Only stdlib is used so the CI action can run this with the runner Python.
"""
import argparse
import os
from pathlib import Path
import sys
import re
import subprocess
import tempfile
import zipfile


# Measured from the successful Android CI run for #142 (Qt 6.11, 2026-10-09).
BASELINE_APK_BYTES = {
    "arm64-v8a": 107699822,
    "x86_64": 111895846,
}


OPENSSL_RUNTIME = {"libssl_3.so", "libcrypto_3.so"}


def verify_openssl_inventory(libraries, lib_prefix):
    names = [item.filename[len(lib_prefix):] for item in libraries
             if re.match(r"lib(?:ssl|crypto)(?:[_.-]|$)", item.filename[len(lib_prefix):])]
    if sorted(names) != sorted(OPENSSL_RUNTIME):
        raise ValueError(f"Expected one shared OpenSSL runtime pair, found: {names}")


def verify_openssl_dependencies(archive, abi, readelf):
    prefix = f"lib/{abi}/"
    provider = f"libplugins_crypto_qca_ossl_{abi}.so"
    with tempfile.TemporaryDirectory() as tmp:
        for name, required in ((provider, OPENSSL_RUNTIME),
                               ("libssl_3.so", {"libcrypto_3.so"})):
            path = Path(tmp) / name
            path.write_bytes(archive.read(prefix + name))
            output = subprocess.check_output([readelf, "-d", str(path)], text=True)
            needed = set(re.findall(r"\(NEEDED\).*?\[([^\]]+)\]", output))
            if not required <= needed:
                raise ValueError(f"{name}: missing shared OpenSSL dependencies {sorted(required - needed)}")
            unexpected = {n for n in needed if re.match(r"lib(?:ssl|crypto)(?:[_.-]|$)", n)} - OPENSSL_RUNTIME
            if unexpected:
                raise ValueError(f"{name}: unexpected OpenSSL dependencies {sorted(unexpected)}")


def verify_application_elf(archive, main_name, linked_elf: Path, strip_tool=None, static=False):
    linked_size = linked_elf.stat().st_size
    packaged_size = archive.getinfo(main_name).file_size
    if max(linked_size, packaged_size) > (112 if static else 32) * 1024 * 1024:
        raise ValueError("Release application library is unexpectedly large")
    packaged = archive.read(main_name)
    if packaged == linked_elf.read_bytes():
        return packaged_size

    # AGP strips release JNI symbols using the NDK when it is available.
    # Reproduce that operation on a disposable copy of the verified linker
    # output. Never alter Ninja's output or accept an arbitrary smaller ELF.
    if strip_tool:
        with tempfile.TemporaryDirectory() as tmp:
            stripped = Path(tmp) / "stripped.so"
            subprocess.run([strip_tool, "--strip-unneeded", "-o", str(stripped),
                            str(linked_elf)], check=True)
            if packaged == stripped.read_bytes():
                return packaged_size
    raise ValueError("Packaged AnyKeep library differs from the verified linked ELF")


def inspect_apk(apk_path: Path, abi: str, linked_elf: Path, readelf=None, strip_tool=None, static=False) -> str:
    lib_prefix = f"lib/{abi}/"
    main_name = f"{lib_prefix}libanykeep_{abi}.so"
    with zipfile.ZipFile(apk_path) as archive:
        libraries = sorted(
            (item for item in archive.infolist()
             if item.filename.startswith(lib_prefix) and item.filename.endswith(".so")),
            key=lambda item: item.file_size,
            reverse=True,
        )
        lib_map = {item.filename: item for item in libraries}
        if main_name not in lib_map:
            raise ValueError(f"Missing application library: {main_name}")
        linked_size = verify_application_elf(archive, main_name, linked_elf, strip_tool, static)

        # Only the expected ABI is allowed; no accidental universal APK.
        other_abi_libs = [
            item.filename for item in archive.infolist()
            if item.filename.startswith("lib/")
            and item.filename.endswith(".so")
            and not item.filename.startswith(lib_prefix)
        ]
        if other_abi_libs:
            raise ValueError(f"Unexpected libraries from other ABIs: {other_abi_libs[:10]}")

        tooling = [
            name for name in lib_map if "/libplugins_qmltooling_" in name
        ]
        if tooling:
            raise ValueError(f"QML debug/profiling plugins still packaged: {tooling}")

        # The APK must retain Material/Basic, but never ship alternative
        # desktop/Windows styles. These are filtered from the deployment-time
        # Qt qmlimportscanner output before androiddeployqt resolves them.
        unused_styles = ("Fusion", "Imagine", "Universal", "FluentWinUI3")
        unexpected = [
            name for name in lib_map
            if any(
                f"QtQuick_Controls_{style}_" in name
                or f"Qt6QuickControls2{style}" in name
                for style in unused_styles
            )
        ]
        if unexpected:
            raise ValueError(f"Unused Qt Quick Controls style libraries still packaged: {unexpected}")

        apk_size = apk_path.stat().st_size
        if apk_size > 140 * 1024 * 1024:
            raise ValueError("Release APK is unexpectedly large after stripping")
        if static:
            if len(libraries) != 1 or not readelf:
                raise ValueError("Static Android requires one native library and ELF inspection")
            dynamic = subprocess.check_output([readelf, "-d", str(linked_elf)], text=True)
            needed = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic))
            allowed = {"lib" + name + ".so" for name in (
                "android", "log", "c", "dl", "m", "z", "EGL", "GLESv2", "GLESv3",
                "aaudio", "jnigraphics", "mediandk", "OpenSLES")}
            if "libc.so" not in needed or needed - allowed:
                raise ValueError(f"Invalid static Android dependencies: {sorted(needed)}")
            return (f"### Static Android APK inventory: {abi}\n\n"
                    f"- APK: {apk_size:,} bytes\n- Single application ELF: {linked_size:,} bytes\n"
                    f"- System dependencies: {', '.join(sorted(needed))}\n")

        # These are runtime dependencies; stripping tooling must not eliminate
        # the Android platform, TLS, Material style, or multimedia support.
        required = (
            f"libplugins_platforms_qtforandroid_{abi}.so",
            f"libplugins_tls_qopensslbackend_{abi}.so",
            f"libplugins_multimedia_androidmediaplugin_{abi}.so",
            f"libplugins_crypto_qca_ossl_{abi}.so",
            f"libplugins_crypto_qca_cyrus_sasl_{abi}.so",
            f"libqml_QtQuick_Controls_Material_qtquickcontrols2materialstyleplugin_{abi}.so",
            f"libqml_QtQuick_Controls_Basic_qtquickcontrols2basicstyleplugin_{abi}.so",
        )
        missing = [name for name in required if f"{lib_prefix}{name}" not in lib_map]
        if missing:
            raise ValueError(f"Essential runtime plugins missing from Android APK: {missing}")

        verify_openssl_inventory(libraries, lib_prefix)
        if readelf:
            verify_openssl_dependencies(archive, abi, readelf)

        styles = [
            item for item in libraries if "QtQuick_Controls_" in item.filename
            or "Qt6QuickControls2" in item.filename
        ]
        qml_plugins = [item for item in libraries if "/libqml_" in item.filename]
        native_plugins = [item for item in libraries if "/libplugins_" in item.filename]

        mib = 1024 * 1024
        baseline = BASELINE_APK_BYTES.get(abi)
        lines = [
            f"### Android APK inventory: {abi}",
            "",
            f"- APK: **{apk_size / mib:.2f} MiB**"
            + (f" (previous {baseline / mib:.2f} MiB; saved {(baseline - apk_size) / mib:.2f} MiB)" if baseline else ""),
            f"- Application ELF: **{linked_size / mib:.2f} MiB**",
            f"- Native shared objects: **{len(libraries)}**",
            "- OpenSSL: one shared runtime pair" + ("; ELF dependencies verified" if readelf else ""),
            f"- Qt runtime plugins: **{len(native_plugins)}**; QML tooling: **0**",
            "- Qt Quick Controls alternatives: **0** (Fusion, Imagine, Universal, FluentWinUI3)",
            f"- QML plugins: **{len(qml_plugins)}**",
            f"- Quick Controls and styles (uncompressed): **{sum(item.file_size for item in styles) / mib:.2f} MiB**",
            "",
            "Largest native objects (uncompressed):",
            "",
            "| Library | MiB |",
            "| --- | ---: |",
        ]
        for item in libraries[:15]:
            lines.append(f"| `{item.filename[len(lib_prefix):]}` | {item.file_size / mib:.2f} |")
        return "\n".join(lines) + "\n"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=Path)
    parser.add_argument("abi", choices=tuple(BASELINE_APK_BYTES))
    parser.add_argument("linked_elf", type=Path)
    parser.add_argument("--readelf", help="NDK llvm-readelf executable for dependency verification")
    parser.add_argument("--strip-tool", help="NDK llvm-strip executable used by Gradle")
    parser.add_argument("--static", action="store_true")
    args = parser.parse_args()
    try:
        report = inspect_apk(args.apk, args.abi, args.linked_elf, args.readelf, args.strip_tool, args.static)
    except (ValueError, OSError, subprocess.CalledProcessError, zipfile.BadZipFile) as exc:
        print(f"Android APK verification failed: {exc}", file=sys.stderr)
        return 1
    print(report)
    if summary := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(summary, "a", encoding="utf-8") as output:
            output.write(report + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
