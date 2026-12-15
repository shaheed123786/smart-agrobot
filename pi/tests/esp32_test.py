import socket
import time

ESP32_IP = "10.212.220.13"
ESP32_PORT = 80

def main():
    print("Connecting to ESP32...")

    try:
        with socket.create_connection(
            (ESP32_IP, ESP32_PORT), timeout=5
        ) as sock:
            sock.settimeout(3)

            greeting = sock.recv(1024).decode(
                errors="replace"
            ).strip()
            print("ESP32:", greeting)

            print("Heartbeat test started.")
            print("No movement commands will be sent.")
            print("Press Ctrl+C to stop.\n")

            count = 0

            while True:
                sock.sendall(b"PING\n")
                time.sleep(0.5)

                response = sock.recv(1024).decode(
                    errors="replace"
                ).strip()

                if not response:
                    print("Empty response: connection may be closed.")
                    break

                if "PONG" not in response:
                    print("Unexpected response:", repr(response))
                    break

                count += 1
                print(f"Heartbeat OK #{count}: {response!r}")
                time.sleep(0.5)

    except KeyboardInterrupt:
        print("\nHeartbeat test stopped.")

    except (OSError, socket.timeout) as e:
        print("\nHeartbeat test failed:", e)

if __name__ == "__main__":
    main()
