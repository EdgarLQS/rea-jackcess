"""Verify the installed runtime, then consume it outside the source build."""
from pathlib import Path
import os
import subprocess
import sys

prefix = Path(sys.argv[1]).resolve()
suffix = { "win32": ".dll", "darwin": ".dylib", "linux": ".so" }[sys.platform]
expected = ("rea_jackcess" if os.name == "nt" else "librea_jackcess") + suffix
libraries = list(prefix.rglob("*" + suffix))
if len(libraries) != 1 or libraries[0].name != expected:
    raise SystemExit(f"Expected only {expected}, found {libraries}")

def run(*args):
    subprocess.run(args, check=True)

cli = prefix / "bin" / ("rea-jackcess.exe" if os.name == "nt" else "rea-jackcess")
sample = Path("test_data_only_read/test_mdb.mdb").resolve()
run(cli, "--version")
run(cli, "inspect", sample)
if os.name == "nt":
    os.environ["PATH"] = str(cli.parent) + os.pathsep + os.environ["PATH"]
consumer = Path("build/shared-consumer")
run("cmake", "-S", "tools/validation/package-consumer", "-B", consumer,
    f"-DCMAKE_PREFIX_PATH={prefix}", f"-DREA_SAMPLE={sample}", "-DCMAKE_BUILD_TYPE=Release")
run("cmake", "--build", consumer, "--config", "Release")
run("ctest", "--test-dir", consumer, "-C", "Release", "--output-on-failure")
