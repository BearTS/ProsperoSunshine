"""Native-only timing and login regression tests; no console or external data."""
import os
from pathlib import Path
import subprocess
import sys
import time

binary = Path(sys.argv[1]).resolve()
scratch = Path(sys.argv[2]).resolve()
cases = [("dynamic", {}), ("login_failure", {"PROBE_TEST_LOGIN_FAIL": "1"}),
         ("blocked_profile", {"PROBE_TEST_BLOCK": "1"}),
         ("blocked_discovery", {"PROBE_TEST_DISCOVERY_BLOCK": "1"}),
         ("blocked_owner", {"PROBE_TEST_QUERY_BLOCK": "1"}),
         ("fault_trace", {"PROBE_TEST_FAULT": "1"})]
for name, variables in cases:
    directory = scratch / name
    directory.mkdir()
    start = time.monotonic()
    process = subprocess.run([str(binary)], cwd=directory, env={**os.environ, **variables}, timeout=5)
    duration = time.monotonic() - start
    logs = list(directory.glob("*.txt"))
    assert len(logs) == 1
    text = logs[0].read_text()
    if name == "fault_trace":
        assert process.returncode != 0 and duration < 1
        assert "fatal signal=SIGSEGV action=process_exit" in text
        print("PASS fatal signal trace and immediate process exit", flush=True)
        continue
    assert process.returncode == 0
    assert 2.9 <= duration < 4.5, (name, duration)
    assert text.count("watchdog elapsed_ms=") == 3
    assert text.endswith("stop reason=duration_limit action=process_exit\n")
    assert "missing_or_invalid_ids" not in text
    if name.startswith("blocked"):
        assert text.count("sample_begin") == 1 and "sample_end" not in text
    else:
        assert text.count("sample_begin") == text.count("sample_end") == 3
        assert text.count("mock_mbus_prepare") == 1
        assert "profile=0x00000123 controllers=1" in text
        assert "profile=0x00000456 controllers=1" in text
        last = text.split("sample_begin scheduled_s=2")[1]
        assert "profile=0x00000123 controllers=0" in last
        assert "profile=0x00000456 controllers=0" in last
        if name == "login_failure":
            assert text.count("logged_in=unknown") == 6
        else:
            assert text.count("logged_in=yes") == 3
            assert text.count("logged_in=no") == 3
    print(f"PASS {name}: exited in {duration:.3f}s", flush=True)
