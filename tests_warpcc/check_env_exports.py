# MIT License, see LICENSE
# usage: check_env_exports.py COMPILER   (Linux)
import ctypes, os, subprocess, sys

cc = sys.argv[1]
src, lib = "tests_warpcc/libenv_exports.cpp", "tests_warpcc/libenv_exports.so"
base = [cc, "-std=c++23", "-O3", "-shared", "-fPIC", src, "-o", lib]

os.environ["WARPCC_BEFORE"] = "one"
r = subprocess.run(base, capture_output=True, text=True)
assert r.returncode == 0, r.stderr
missing = ["by_value", "returns_struct", "takes_callback", "variadic"]
for name in missing:
    assert f"'{name}' is not exported" in r.stderr, f"no warning for {name}: {r.stderr}"
assert r.stderr.count("is not exported") == len(missing), r.stderr
assert "is not exported" not in subprocess.run(base + ["-Wno-shared-export"], capture_output=True, text=True).stderr
assert subprocess.run(base + ["-Werror"], capture_output=True).returncode != 0
subprocess.run(base, capture_output=True, check=True)

l = ctypes.CDLL(os.path.abspath(lib))
for name in missing:
    assert not hasattr(l, name), name
assert l.uses_internal
assert l.env_is(b"WARPCC_BEFORE", b"one") == 1  # set before loading
assert l.env_is(b"WARPCC_AFTER", b"") == -1
for k in range(200):  # changes of the host, which may move its environment
    os.environ[f"WARPCC_AFTER{k}"] = str(k)
    assert l.env_is(f"WARPCC_AFTER{k}".encode(), str(k).encode()) == 1
del os.environ["WARPCC_BEFORE"]
assert l.env_is(b"WARPCC_BEFORE", b"one") == -1
libc = ctypes.CDLL(None)  # changes of the library
libc.getenv.restype = ctypes.c_char_p
assert l.env_set(b"WARPCC_LIB", b"two") == 0 and libc.getenv(b"WARPCC_LIB") == b"two"
assert l.env_unset(b"WARPCC_LIB") == 0 and libc.getenv(b"WARPCC_LIB") is None
print("ENV_EXPORTS PASS")
