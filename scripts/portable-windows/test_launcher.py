#!/usr/bin/env python3
"""Build and run the native test bootstrap on Windows or with Wine.

Only the TEST-compiled bootstrap accepts the fake extractor. The fixture checks
the launcher's Win32 behavior independently of PowerShell.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import shutil
import subprocess
import zipfile


def winpath(path):
    return "Z:" + str(path.resolve()).replace("/", "\\")


def localpath(path, env):
    if path.startswith("Z:"):
        return Path(path[2:].replace("\\", "/"))
    return Path(env["WINEPREFIX"]) / "drive_c" / path[3:].replace("\\", "/")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--toolchain", type=Path, help="Directory containing the LLVM MinGW binaries")
    parser.add_argument("--compiler", default="gcc")
    parser.add_argument("--windres", default="windres")
    parser.add_argument("--wine", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    output = args.output.resolve()
    output.mkdir(parents=True, exist_ok=True)
    # Debian's extracted Wine needs its separate Windows zlib next to GUI PEs.
    if args.wine:
        wine_zlib = args.wine.resolve().parents[2] / "x86_64-w64-mingw32/lib/zlib1.dll"
        if wine_zlib.is_file():
            shutil.copyfile(wine_zlib, output / "zlib1.dll")
    compiler = args.compiler
    windres = args.windres
    if args.toolchain:
        compiler = args.toolchain.resolve() / "x86_64-w64-mingw32-clang"
        windres = args.toolchain.resolve() / "x86_64-w64-mingw32-windres"
    flags = ["-std=c11", "-Wall", "-Wextra", "-Wshadow", "-Wformat=2", "-Wundef",
             "-Wstrict-prototypes", "-Wmissing-prototypes", "-Werror", "-municode"]
    fake = output / "native fake 测试 & apostrophe's.exe"
    subprocess.run([str(compiler), *flags, str(source / "fake_payload.c"), "-o", str(fake)], check=True)
    payload = output / "fake.zip"
    with zipfile.ZipFile(payload, "w") as archive:
        archive.writestr("fixture.txt", "native test fixture\n")
    resource = output / "payload.rc"
    resource.write_text('101 RCDATA "' + payload.as_posix() + '"\n', encoding="utf-8")
    obj = output / "payload.o"
    subprocess.run([str(windres), "-i", str(resource), "-o", str(obj)], check=True)
    launcher = output / "portable-test.exe"
    subprocess.run([str(compiler), *flags, "-mwindows", "-DPORTHOLE_PORTABLE_TEST=1",
                    str(source / "launcher.c"), str(obj), "-lole32", "-o", str(launcher)], check=True)
    def child_path(path):
        return winpath(path) if args.wine else str(path)

    def host_path(path, env):
        return localpath(path, env) if args.wine else Path(path)

    def run_case(mode, label=None):
        label = label or mode
        result, marker = output / (label + ".result"), output / (label + ".marker")
        result.unlink(missing_ok=True)
        marker.unlink(missing_ok=True)
        env = dict(os.environ, PORTHOLE_PORTABLE_TEST_EXTRACTOR=child_path(fake),
                   PORTHOLE_PORTABLE_TEST_RESULT=child_path(result),
                   PORTHOLE_PORTABLE_TEST_MARKER=child_path(marker), PORTHOLE_PORTABLE_TEST_MODE=mode)
        command = [str(launcher)]
        if args.wine:
            command.insert(0, str(args.wine.resolve()))
        completed = subprocess.run(command, env=env,
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=45)
        (output / (label + ".output.log")).write_bytes(completed.stdout)
        assert result.exists(), f"Native code did not produce {result}; Wine exit={completed.returncode}"
        text = result.read_text(encoding="utf-8")
        runtime = text.rsplit("\nRuntime: ", 1)[1]
        assert not host_path(runtime, env).exists(), runtime
        if mode in ("ok", "slow"):
            assert text.startswith("OK\n") and completed.returncode == 0, text
            assert marker.read_text() == "NATIVE_APP_RAN\n"
            winlog = text.splitlines()[1]
            assert host_path(winlog, env) == launcher.with_suffix(".log"), winlog
            logged = host_path(winlog, env).read_text(encoding="utf-8", errors="replace")
            assert "FAKE APP STDOUT" in logged and "FAKE APP STDERR" in logged
        else:
            assert text.startswith("ERROR\n") and "Log:" in text, text
            assert completed.returncode != 0
            winlog = text.split("Log: ", 1)[1].splitlines()[0]
            assert "Code:" in host_path(winlog, env).read_text(encoding="utf-8", errors="replace")
            if mode != "app-fail":
                assert not marker.exists()
            if mode == "cancel":
                assert "cancelled" in text, text
        print(f"{label}: launch, cleanup and log assertions passed")
        return runtime

    for mode in ("ok", "extract-fail", "missing-helper", "app-fail", "cancel"):
        run_case(mode)
    with ThreadPoolExecutor(max_workers=2) as workers:
        first = workers.submit(run_case, "slow", "concurrent-first")
        second = workers.submit(run_case, "slow", "concurrent-second")
        assert first.result() != second.result()


if __name__ == "__main__":
    main()
