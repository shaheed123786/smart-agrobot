import socket
import time

ESP32_IP = "10.212.220.13"
ESP32_PORT = 80

sock = None
reader = None

def read_line():
    line = reader.readline()
    if not line:
        raise ConnectionError("ESP32 disconnected")
    return line.decode(errors="replace").strip()

try:
    sock = socket.create_connection(
        (ESP32_IP, ESP32_PORT), timeout=5
    )
    sock.settimeout(3)
    reader = sock.makefile("rwb", buffering=0)

    print("ESP32:", read_line())

    # Start walking
    reader.write(b"FORWARD\n")
    print("FORWARD:", read_line())

    print("Walking test: 5 seconds maximum")

    start = time.monotonic()
    while time.monotonic() - start < 5:
        reader.write(b"PING\n")
        print("Heartbeat:", read_line())
        time.sleep(0.8)

    # Stop gait while holding current servo commands
    reader.write(b"HALT\n")
    print("HALT:", read_line())

except Exception as e:
    print("ERROR:", repr(e))
    print("If walking started, use the accessible power cutoff if needed.")

finally:
    if sock is not None:
        sock.close()
