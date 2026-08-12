import threading
import queue
import json

class StreamQueue:
    def __init__(self, stream):
        self.stream = stream
        self.queue = queue.Queue()
        self.thread = threading.Thread(target=self._populate_queue)
        self.thread.daemon = True
        self.thread.start()

    def _populate_queue(self):
        while True:
            line = self.stream.readline()
            if line:
                self.queue.put(line)
            else:
                self.queue.put(None)
                break

    def readline(self, timeout=10.0):
        try:
            return self.queue.get(timeout=timeout)
        except queue.Empty:
            return None

def send_json_rpc(process, req, timeout=10.0):
    process.stdin.write(json.dumps(req) + "\n")
    process.stdin.flush()
    stdout_queue = getattr(process, "stdout_queue", None)
    while True:
        if stdout_queue:
            line = stdout_queue.readline(timeout=timeout)
        else:
            line = process.stdout.readline()
        if not line:
            return None
        parsed = json.loads(line.strip())
        if "id" in parsed:
            return parsed

def send_request(proc, method, params=None, req_id=1, timeout=10.0):
    if method in ["initialize", "tools/list", "tools/call", "resources/list", "resources/read"]:
        req = {
            "jsonrpc": "2.0",
            "id": req_id,
            "method": method,
            "params": params or {}
        }
    else:
        req = {
            "jsonrpc": "2.0",
            "id": req_id,
            "method": "tools/call",
            "params": {
                "name": method,
                "arguments": params or {}
            }
        }
    proc.stdin.write(json.dumps(req) + "\n")
    proc.stdin.flush()
    stdout_queue = getattr(proc, "stdout_queue", None)
    while True:
        if stdout_queue:
            line = stdout_queue.readline(timeout=timeout)
        else:
            line = proc.stdout.readline()
        if not line:
            return None
        parsed = json.loads(line.strip())
        if "id" in parsed:
            return parsed
