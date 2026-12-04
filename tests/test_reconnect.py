import os
import sys
import time
import shutil
import subprocess

mock_home = os.path.expanduser("~/mock_home")
baudrate = 57600


def setup_config():
    os.makedirs(os.path.join(mock_home, ".config/picocom"), exist_ok=True)
    config_path = os.path.join(mock_home, ".config/picocom/config")
    with open(config_path, "w") as f:
        f.write("""
[default]
baudrate = 57600

[rpi3]
device = /tmp/ttyV0
baudrate = 115200
""")
    os.environ["HOME"] = mock_home

def test_profile_resolution():
    print("Testing profile resolution...")
    m_fd, s_fd = os.openpty()
    s_name = os.ttyname(s_fd)
    
    # Update config file to use s_name
    os.makedirs(os.path.join(mock_home, ".config/picocom"), exist_ok=True)
    config_path = os.path.join(mock_home, ".config/picocom/config")
    with open(config_path, "w") as f:
        f.write(f"""
[default]
baudrate = 57600

[rpi3]
device = {s_name}
baudrate = 115200
""")

    try:
        m_fd_in, s_fd_in = os.openpty()
        import struct
        import fcntl
        import termios
        fcntl.ioctl(m_fd_in, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 150, 0, 0))
        proc = subprocess.Popen(["./picocom", "rpi3"],
                                stdin=s_fd_in, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                text=True, start_new_session=True)
        os.close(s_fd_in)
        time.sleep(0.5)
        # Send C-a C-h
        os.write(m_fd_in, b"\x01\x08")
        time.sleep(0.5)
        # Send C-a C-x
        os.write(m_fd_in, b"\x01\x18")
        
        try:
            proc.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            proc.kill()
            os.close(m_fd_in)
            os.close(m_fd)
            os.close(s_fd)
            print("FAIL: picocom did not exit after C-a C-x!")
            sys.exit(1)
            
        stdout, stderr = proc.communicate()
        os.close(m_fd_in)
        os.close(m_fd)
        os.close(s_fd)
        output = stdout + stderr
        
        if f"port is        : {s_name}" not in output:
            print("FAIL: Profile port name not resolved in side-by-side help!")
            print(output)
            sys.exit(1)
        if "baudrate is    : 115200" not in output:
            print("FAIL: Profile baudrate not resolved in side-by-side help!")
            print(output)
            sys.exit(1)
        print("Pass: Profile resolution matches config in side-by-side help.")
    finally:
        # Reset setup_config() so other tests have correct default settings
        setup_config()

def test_no_reconnect():
    print("Testing --no-reconnect behavior...")
    # Verify that when target port does not exist, --no-reconnect exits immediately without waiting
    start_time = time.time()
    p = subprocess.run(["./picocom", "--no-reconnect", "/tmp/non_existent_port"], capture_output=True, text=True)
    elapsed = time.time() - start_time
    output = p.stdout + p.stderr
    if elapsed > 2.0:
        print(f"FAIL: --no-reconnect block-waited too long ({elapsed:.2f}s)!")
        sys.exit(1)
    if "cannot open /tmp/non_existent_port" not in output:
        print("FAIL: Error message not found on failure!")
        print(output)
        sys.exit(1)
    print("Pass: --no-reconnect fails immediately when device is not present.")

def test_auto_connect_latest():
    print("Testing --auto-connect latest behavior...")
    mock_sys = os.path.join(mock_home, "mock_sys")
    if os.path.exists(mock_sys):
        shutil.rmtree(mock_sys)
    os.makedirs(mock_sys)

    # Create virtual PTY
    m_fd, s_fd = os.openpty()
    s_name = os.ttyname(s_fd)

    # Write mock device entries
    # Device 1: older
    dev1_path = os.path.join(mock_sys, "ttyM0")
    with open(dev1_path, "w") as f:
        f.write("/dev/null")
    os.utime(dev1_path, (time.time() - 100, time.time() - 100))

    # Device 2: newer (mapped to s_name PTY)
    dev2_path = os.path.join(mock_sys, "ttyM1")
    with open(dev2_path, "w") as f:
        f.write(s_name)
    os.utime(dev2_path, (time.time(), time.time()))

    env = os.environ.copy()
    env["PICOCOM_SYS_CLASS_TTY"] = mock_sys

    m_fd_in, s_fd_in = os.openpty()
    import struct
    import fcntl
    import termios
    fcntl.ioctl(m_fd_in, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 150, 0, 0))

    proc = subprocess.Popen(["./picocom", "--auto-connect", "latest"],
                            stdin=s_fd_in, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, env=env, start_new_session=True)
    os.close(s_fd_in)
    time.sleep(1.0)
    
    # Send C-a C-h
    os.write(m_fd_in, b"\x01\x08")
    time.sleep(0.5)
    # Send C-a C-x
    os.write(m_fd_in, b"\x01\x18")
    
    try:
        proc.wait(timeout=2.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        os.close(m_fd_in)
        os.close(m_fd)
        os.close(s_fd)
        print("FAIL: --auto-connect latest did not exit after C-a C-x!")
        sys.exit(1)
        
    stdout, stderr = proc.communicate()
    os.close(m_fd_in)
    os.close(m_fd)
    os.close(s_fd)
    output = stdout + stderr

    if f"port is        : {s_name}" not in output:
        print("FAIL: --auto-connect latest did not connect to the newest device!")
        print(output)
        sys.exit(1)
    print("Pass: --auto-connect latest connected to correct newest device.")

def test_auto_connect_new():
    print("Testing --auto-connect new behavior...")
    mock_sys = os.path.join(mock_home, "mock_sys")
    if os.path.exists(mock_sys):
        shutil.rmtree(mock_sys)
    os.makedirs(mock_sys)

    # Write a pre-existing older device
    dev1_path = os.path.join(mock_sys, "ttyM0")
    with open(dev1_path, "w") as f:
        f.write("/dev/null")
    os.utime(dev1_path, (time.time() - 100, time.time() - 100))

    env = os.environ.copy()
    env["PICOCOM_SYS_CLASS_TTY"] = mock_sys

    m_fd_in, s_fd_in = os.openpty()
    import struct
    import fcntl
    import termios
    fcntl.ioctl(m_fd_in, termios.TIOCSWINSZ, struct.pack('HHHH', 24, 150, 0, 0))

    # Start picocom in background waiting for new tty
    proc = subprocess.Popen(["./picocom", "--auto-connect", "new"],
                            stdin=s_fd_in, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, env=env, start_new_session=True)
    os.close(s_fd_in)
    time.sleep(0.5)

    # Create virtual PTY to connect to
    m_fd, s_fd = os.openpty()
    s_name = os.ttyname(s_fd)

    # Plug in device 2 (new device)
    dev2_path = os.path.join(mock_sys, "ttyM1")
    with open(dev2_path, "w") as f:
        f.write(s_name)
    os.utime(dev2_path, (time.time() + 10, time.time() + 10))

    time.sleep(1.5)
    
    # Send C-a C-h
    os.write(m_fd_in, b"\x01\x08")
    time.sleep(0.5)
    # Send C-a C-x
    os.write(m_fd_in, b"\x01\x18")
    
    try:
        proc.wait(timeout=2.0)
    except subprocess.TimeoutExpired:
        proc.kill()
        os.close(m_fd_in)
        os.close(m_fd)
        os.close(s_fd)
        print("FAIL: --auto-connect new did not exit after C-a C-x!")
        sys.exit(1)
        
    stdout, stderr = proc.communicate()
    os.close(m_fd_in)
    os.close(m_fd)
    os.close(s_fd)
    output = stdout + stderr

    if f"port is        : {s_name}" not in output:
        print("FAIL: --auto-connect new did not connect to the newly plugged device!")
        print(output)
        sys.exit(1)
    print("Pass: --auto-connect new dynamically resolved and connected to the new device.")

def test_color_options():
    print("Testing color options...")
    
    # 1. Test --color list
    p = subprocess.run(["./picocom", "--color", "list"], capture_output=True, text=True)
    output = p.stdout + p.stderr
    if "Available color values:" not in output or "256-color palette:" not in output:
        print("FAIL: --color list did not print color info!")
        print(output)
        sys.exit(1)
        
    # 2. Test --color none (should NOT contain escape codes for coloring)
    p = subprocess.run(["./picocom", "--no-reconnect", "--color", "none", "/tmp/non_existent_port"], capture_output=True, text=True)
    output = p.stdout + p.stderr
    if "\x1b[1m" in output or "\x1b[38;5;" in output or "\x1b[0m" in output:
        print("FAIL: --color none contains color escape sequences!")
        print(repr(output))
        sys.exit(1)
            
    # 3. Test --color bold (default)
    p = subprocess.run(["./picocom", "--no-reconnect", "--color", "bold", "/tmp/non_existent_port"], capture_output=True, text=True)
    output = p.stdout + p.stderr
    if "\x1b[1m" not in output or "\x1b[0m" not in output:
        print("FAIL: --color bold does not contain bold escape sequences!")
        print(repr(output))
        sys.exit(1)
        
    # 4. Test --color 12
    p = subprocess.run(["./picocom", "--no-reconnect", "--color", "12", "/tmp/non_existent_port"], capture_output=True, text=True)
    output = p.stdout + p.stderr
    if "\x1b[38;5;12m" not in output or "\x1b[0m" not in output:
        print("FAIL: --color 12 does not contain correct color escape sequences!")
        print(repr(output))
        sys.exit(1)

    # 5. Test NO_COLOR environment variable support
    env = os.environ.copy()
    env["NO_COLOR"] = "1"
    p = subprocess.run(["./picocom", "--no-reconnect", "/tmp/non_existent_port"], capture_output=True, text=True, env=env)
    output = p.stdout + p.stderr
    if "\x1b[1m" in output or "\x1b[38;5;" in output or "\x1b[0m" in output:
        print("FAIL: NO_COLOR=1 was set, but output contains color escape sequences!")
        print(repr(output))
        sys.exit(1)
        
    # 6. Test NO_COLOR overridden by explicit --color bold
    p = subprocess.run(["./picocom", "--no-reconnect", "--color", "bold", "/tmp/non_existent_port"], capture_output=True, text=True, env=env)
    output = p.stdout + p.stderr
    if "\x1b[1m" not in output or "\x1b[0m" not in output:
        print("FAIL: NO_COLOR=1 was overridden by --color bold, but escape sequences are missing!")
        print(repr(output))
        sys.exit(1)

    print("Pass: Color options work as specified.")

def test_wait_exit_key_sequence():
    print("Testing Ctrl-A + Ctrl-X termination during wait...")
    m_fd, s_fd = os.openpty()
    proc = subprocess.Popen(["./picocom", "/tmp/non_existent_port"],
                            stdin=s_fd, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            text=True, start_new_session=True)
    os.close(s_fd)
    time.sleep(0.5)
    os.write(m_fd, b"\x01\x18")
    try:
        proc.wait(timeout=2.0)
    except subprocess.TimeoutExpired:
        print("FAIL: picocom did not exit on Ctrl-A + Ctrl-X during wait!")
        proc.kill()
        os.close(m_fd)
        sys.exit(1)
        
    stdout, stderr = proc.communicate()
    os.close(m_fd)
    output = stdout + stderr
    if "Terminating..." not in output:
        print("FAIL: Terminating message not found on Ctrl-A + Ctrl-X exit!")
        print(output)
        sys.exit(1)
    print("Pass: Ctrl-A + Ctrl-X successfully terminates picocom during wait.")

def test_version_option():
    print("Testing --version option...")
    p = subprocess.run(["./picocom", "--version"], capture_output=True, text=True)
    output = p.stdout + p.stderr
    if p.returncode != 0:
        print(f"FAIL: --version exited with non-zero code {p.returncode}!")
        print(output)
        sys.exit(1)
    if "picocom version" not in output:
        print("FAIL: --version did not output version info!")
        print(output)
        sys.exit(1)
    print("Pass: --version option prints version info and exits successfully.")

if __name__ == "__main__":
    orig_home = os.environ.get("HOME")
    try:
        print("Building picocom...")
        subprocess.run(["make"], check=True)
        setup_config()
        test_profile_resolution()
        test_no_reconnect()
        test_auto_connect_latest()
        test_auto_connect_new()
        test_color_options()
        test_wait_exit_key_sequence()
        test_version_option()
        print("ALL TESTS PASSED SUCCESSFULLY!")
    finally:
        if os.path.exists(mock_home):
            shutil.rmtree(mock_home)
        if orig_home is not None:
            os.environ["HOME"] = orig_home

