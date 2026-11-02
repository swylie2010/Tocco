"""Whole-app quality pass: real MCP discovery and sound search, isolated profile.

No device, external service or personal song. One short-lived app process.
Run through run.ps1; TOCCO_TEST_EXE selects the executable to qualify.
"""
import shutil
import uuid
from pathlib import Path

from harness import send_json_rpc
from test_f72_take_away import App


def run():
    root = Path("tests/temp").resolve() / ("quality-catalogue-" + uuid.uuid4().hex)
    root.mkdir(parents=True)
    app = App(root, root / "profile")
    failures = []
    try:
        catalogue = send_json_rpc(app.process, {"jsonrpc": "2.0", "id": 1000, "method": "tools/list"})
        names = [tool["name"] for tool in catalogue["result"]["tools"]]
        duplicates = sorted({name for name in names if names.count(name) > 1})
        if duplicates:
            failures.append("duplicate tool names: " + ", ".join(duplicates))
        for query, minimum in (("drums", 32), ("bass", 32), ("guitar", 20)):
            result = app.call("list_loops", {"query": query, "limit": 100})
            count = result["total"]
            print(f"SEARCH {query}: {count}")
            if count < minimum:
                failures.append(f"{query}: found {count}, expected at least {minimum} shipped loops")
        assert not failures, "; ".join(failures)
        print(f"QUALITY CATALOGUE PASSED: {len(names)} unique tools; all three musical roles found")
    finally:
        app.close()
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    run()
