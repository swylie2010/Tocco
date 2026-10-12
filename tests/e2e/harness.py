import threading
import queue
import json
import time
import sys
import subprocess

class HarnessTimeoutError(RuntimeError):
    """Raised when send_json_rpc or send_request times out waiting for a matching JSON-RPC response."""
    pass

class StreamQueue:
    def __init__(self, stream):
        self.stream = stream
        self.queue = queue.Queue()
        self.eof_reached = False
        self.thread = threading.Thread(target=self._populate_queue)
        self.thread.daemon = True
        self.thread.start()

    def _populate_queue(self):
        while self.stream and not getattr(self.stream, "closed", False):
            line = self.stream.readline()
            if line:
                self.queue.put(line)
            else:
                self.eof_reached = True
                self.queue.put(None)
                break

    def readline(self, timeout=10.0):
        try:
            return self.queue.get(timeout=timeout)
        except queue.Empty:
            return None

def parse_or_fail(text, source="unspecified"):
    try:
        return json.loads(text)
    except Exception as err:
        snippet = (text[:200] + "...") if len(text) > 200 else text
        raise RuntimeError(f"Failed to parse JSON from {source}: {err}\nRaw text: {snippet!r}")

def terminate_and_wait(proc, timeout=5.0, name="Process"):
    if proc is None:
        return
    try:
        proc.terminate()
    except Exception:
        pass
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        print(f"[cleanup warning] {name} did not exit within {timeout}s after terminate(), sending kill()", file=sys.stderr)
        try:
            proc.kill()
            proc.wait(timeout=timeout)
        except Exception as e:
            print(f"[cleanup warning] Exception waiting for {name} after kill(): {e}", file=sys.stderr)

def drain_stderr(proc, timeout=2.0, max_lines=1000, prefix="HOST LOG: "):
    if not hasattr(proc, "stderr_queue") or proc.stderr_queue is None:
        return []
    lines = []
    deadline = time.monotonic() + timeout
    count = 0
    while time.monotonic() < deadline and count < max_lines:
        line = proc.stderr_queue.readline(timeout=0.05)
        if not line:
            break
        lines.append(line)
        count += 1
        if prefix:
            print(f"{prefix}{line.strip()}")
    if time.monotonic() >= deadline or count >= max_lines:
        print(f"[drain_stderr] Hit limit (drained {count} lines in {timeout:.1f}s)", file=sys.stderr)
    return lines

def _recv_matching_response(proc, req_id, method_name, timeout=10.0):
    stdout_queue = getattr(proc, "stdout_queue", None)
    deadline = time.monotonic() + timeout
    recent_lines = []

    while True:
        now = time.monotonic()
        remaining = deadline - now
        if remaining <= 0:
            last_seen = "\n".join(recent_lines[-5:]) if recent_lines else "<no output>"
            raise HarnessTimeoutError(
                f"Timeout of {timeout:.1f}s expired waiting for response to {method_name} (req_id={req_id}). "
                f"Last lines seen:\n{last_seen}"
            )

        slice_time = min(remaining, 0.5)
        if stdout_queue:
            line = stdout_queue.readline(timeout=slice_time)
        else:
            line = proc.stdout.readline()

        if not line:
            if time.monotonic() >= deadline:
                last_seen = "\n".join(recent_lines[-5:]) if recent_lines else "<no output>"
                raise HarnessTimeoutError(
                    f"Timeout of {timeout:.1f}s expired waiting for response to {method_name} (req_id={req_id}). "
                    + ("EOF reached." if getattr(stdout_queue, "eof_reached", False)
                       else "No response arrived before the deadline.")
                )
            continue

        line_str = line.strip()
        recent_lines.append(line_str)
        if len(recent_lines) > 20:
            recent_lines.pop(0)

        try:
            parsed = json.loads(line_str)
        except Exception as err:
            print(f"[harness warning] Failed to parse JSON line from peer stdout: {line_str[:100]!r} ({err})")
            continue

        if req_id is not None:
            if parsed.get("id") == req_id:
                return parsed
            elif parsed.get("id") is None and "error" in parsed:
                return parsed
            else:
                print(f"[harness info] Skipping non-matching response (expected req_id={req_id}, got id={parsed.get('id')})")
        elif "id" in parsed:
            return parsed

def send_json_rpc(process, req, timeout=10.0):
    process.stdin.write(json.dumps(req) + "\n")
    process.stdin.flush()
    req_id = req.get("id")
    method_name = req.get("method", "jsonrpc")
    return _recv_matching_response(process, req_id, method_name, timeout=timeout)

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
    return _recv_matching_response(proc, req_id, method, timeout=timeout)
