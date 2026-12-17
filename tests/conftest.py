"""The rehearsal module, built once for the tests that run the live loop on the mock broker or on fast time."""

import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

import nanobind
import pytest


@pytest.fixture(scope="session")
def rehearsal(tmp_path_factory):
    """`tests/rehearsal` built against the installed library; skips without CMake or the library."""
    if shutil.which("cmake") is None:
        pytest.skip("needs CMake")
    build = tmp_path_factory.mktemp("rehearsal")
    command = ["cmake", "-S", Path(__file__).parent / "rehearsal", "-B", build, "-DCMAKE_BUILD_TYPE=Release"]
    command += [f"-DPython_EXECUTABLE={sys.executable}", f"-Dnanobind_DIR={nanobind.cmake_dir()}"]
    configured = subprocess.run(command, capture_output=True, text=True, check=False)
    if "no installed algotradelib" in configured.stderr:
        pytest.skip("no installed algotradelib")
    assert configured.returncode == 0, configured.stderr
    subprocess.run(["cmake", "--build", build, "--config", "Release", "--parallel", "2"], check=True)
    (module,) = (path for path in build.rglob("rehearsal*") if path.suffix in (".so", ".pyd"))
    spec = importlib.util.spec_from_file_location("rehearsal", module)
    built = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(built)
    return built
