"""F53 Q7: the guest helper must not hold hundreds of MB from startup.

Tocco launches guest/stub_guest.py at app start. Measured 2026-10-02: it held
513 MiB private with no song open, because numpy's math library (OpenBLAS)
sets aside ~30 MiB per processor core the moment it loads (16 cores here).
The helper never does matrix math, so that memory bought nothing.

Run: python -m pytest tests/e2e/test_guest_footprint.py
"""
import os
import subprocess
import sys
import time

import psutil

GUEST = os.path.join(os.path.dirname(__file__), "..", "..", "guest", "stub_guest.py")
LIMIT_MIB = 128      # measured 31 MiB after the fix; 513 before
SETTLE_S = 4.0       # imports finish well inside this (measured: steady from 2 s)


def _private_mib_after_start(env):
    """Start the guest the way Tocco does (stdin held open) and read its private bytes."""
    proc = subprocess.Popen([sys.executable, "-u", GUEST], stdin=subprocess.PIPE,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)
    try:
        time.sleep(SETTLE_S)
        assert proc.poll() is None, "guest exited during startup"
        return psutil.Process(proc.pid).memory_info().private / 2**20
    finally:
        proc.kill()
        proc.wait(timeout=15)


def test_guest_holds_little_memory_from_startup():
    env = {k: v for k, v in os.environ.items() if k != "OPENBLAS_NUM_THREADS"}
    mib = _private_mib_after_start(env)
    assert mib < LIMIT_MIB, f"guest holds {mib:.1f} MiB private at startup (limit {LIMIT_MIB})"


def test_guest_ignores_a_machine_wide_thread_setting():
    """A user's own OPENBLAS_NUM_THREADS must not bring the cost back."""
    env = dict(os.environ, OPENBLAS_NUM_THREADS=str(psutil.cpu_count() or 16))
    mib = _private_mib_after_start(env)
    assert mib < LIMIT_MIB, f"guest holds {mib:.1f} MiB private at startup (limit {LIMIT_MIB})"
