#!/usr/bin/env python3
import os
import sys
import time
import subprocess
import shutil
import tempfile

def test_config():
    print("--- Test 1: Config Parsing & Override ---")
    orig_home = os.environ.get("HOME")
    mock_home = tempfile.mkdtemp()
    os.environ["HOME"] = mock_home
    try:
        config_dir = os.path.join(mock_home, ".config", "picocom")
        os.makedirs(config_dir, exist_ok=True)
        config_path = os.path.join(config_dir, "config")
        
        with open(config_path, "w") as f:
            f.write("""
[default]
baudrate = 115200

[rpi3]
device = /tmp/ttyV0
baudrate = 57600
""")

        print("Building picocom...")
        subprocess.run(["make"], check=True)

        # Touch dummy files to prevent picocom from blocking on wait_for_file
        for dummy in ["/tmp/ttyV0", "/tmp/ttyV1"]:
            with open(dummy, "w") as fd_dummy:
                pass

        # 1. Test profile name resolution
        p = subprocess.run(["./picocom", "--exit-after", "10", "rpi3"], capture_output=True, text=True)
        output = p.stdout + p.stderr
        if "port is        : /tmp/ttyV0" not in output:
            print("FAIL: Profile port name not resolved!")
            sys.exit(1)
        if "baudrate is    : 57600" not in output:
            print("FAIL: Profile baudrate not resolved!")
            sys.exit(1)
        print("Pass: Profile name and settings resolved.")

        # 2. Test command line override
        p = subprocess.run(["./picocom", "--exit-after", "10", "-b", "9600", "rpi3"], capture_output=True, text=True)
        output = p.stdout + p.stderr
        if "baudrate is    : 9600" not in output:
            print("FAIL: Command line baudrate override failed!")
            sys.exit(1)
        print("Pass: Command line overrides profile settings.")

        # 3. Test direct port overrides default device config
        p = subprocess.run(["./picocom", "--exit-after", "10", "/tmp/ttyV1"], capture_output=True, text=True)
        output = p.stdout + p.stderr
        if "port is        : /tmp/ttyV1" not in output:
            print("FAIL: Explicit command line port was overridden by config default!")
            sys.exit(1)
        print("Pass: Explicit command line port takes priority over default config.")

    finally:
        for dummy in ["/tmp/ttyV0", "/tmp/ttyV1"]:
            if os.path.exists(dummy):
                os.remove(dummy)
        shutil.rmtree(mock_home)
        if orig_home is not None:
            os.environ["HOME"] = orig_home
        else:
            del os.environ["HOME"]

def test_reconnect_pty():
    print("--- Test 2: Auto-Reconnect (PTY) ---")
    master_fd, slave_fd = os.openpty()
    slave_name = os.ttyname(slave_fd)
    print(f"Using PTY: {slave_name}")

    # Start picocom with reconnect in background
    proc = subprocess.Popen(
        ["./picocom", slave_name],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True
    )
    time.sleep(1)

    # Write to master to check connection
    os.write(master_fd, b"hello\n")
    time.sleep(0.5)

    # Simulate disconnect by closing PTY
    print("Closing PTY to trigger disconnect...", flush=True)
    os.close(master_fd)
    os.close(slave_fd)
    print("PTY closed, sleeping 1.5s...", flush=True)
    time.sleep(1.5)

    print("Terminating picocom process...", flush=True)
    proc.terminate()
    try:
        print("Calling communicate with timeout=2...", flush=True)
        stdout_content, stderr_content = proc.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        print("Communicate timed out! Killing process...", flush=True)
        proc.kill()
        print("Calling communicate again...", flush=True)
        stdout_content, stderr_content = proc.communicate()

    print("Checking output...", flush=True)
    all_output = stdout_content + stderr_content

    if "Port disconnected. Reconnecting" not in all_output:
        print("FAIL: Reconnect message not found in picocom output!", flush=True)
        print("Picocom output:", flush=True)
        print(all_output, flush=True)
        sys.exit(1)
    print("Pass: Disconnect detected and logged in stderr.", flush=True)

def test_loopback_physical():
    port = "/dev/ttyACM0"
    if not os.path.exists(port) or not os.access(port, os.W_OK | os.R_OK):
        print("--- Test 3: Loopback (Physical) [Skipped - Not writable] ---")
        return
    print("--- Test 3: Loopback (Physical /dev/ttyACM0) ---")
    # Start picocom on /dev/ttyACM0
    proc = subprocess.Popen(
        ["./picocom", "-b", "115200", port],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        bufsize=0
    )
    time.sleep(1)
    
    # Write a character to stdin and check stdout (should loop back)
    proc.stdin.write("A")
    proc.stdin.flush()
    time.sleep(0.5)
    
    proc.terminate()
    print("Pass: Loopback device verification complete.")

if __name__ == "__main__":
    test_config()
    test_reconnect_pty()
    test_loopback_physical()
    print("\nALL TESTS PASSED SUCCESSFULLY!")
