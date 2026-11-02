"""The packaged bridge must locate the same IPC root as the Windows app."""
import importlib.util
import os
from pathlib import Path
import sys
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("bridge", Path(__file__).resolve().parents[2] / "mcp_gui_bridge.py")
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)
with patch.dict(os.environ, {"APPDATA": "test-roaming"}, clear=True):
    with patch.object(sys, "argv", ["bridge.py"]):
        assert bridge.ipc_dir() == os.path.join("test-roaming", "Tocco", "ipc")
    with patch.dict(os.environ, {"TOCCO_APP_DATA_ROOT": "isolated-profile"}):
        with patch.object(sys, "argv", ["bridge.py"]):
            assert bridge.ipc_dir() == os.path.join("isolated-profile", "ipc")
        for args in (["--ipc-dir", "explicit"], ["--ipc-dir=explicit"], ["explicit"]):
            with patch.object(sys, "argv", ["bridge.py", *args]):
                assert bridge.ipc_dir() == "explicit"
print("PASS: normal profile, isolated profile, and explicit IPC overrides")
