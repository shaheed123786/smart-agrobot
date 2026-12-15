import time
import socket
import traceback
import threading
import cv2
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from picamera2 import Picamera2
from ultralytics import YOLO
# =================================================
# LIVE CAMERA WEB DASHBOARD
# =================================================

latest_jpeg = None
frame_lock = threading.Lock()

DASHBOARD_HTML = """<!doctype html>
<html>
<head>
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Smart Agrobot Camera</title>
<style>
body {
  margin: 0;
  padding: 24px;
  background: #101820;
  color: #f2f5f7;
  font-family: Arial, sans-serif;
}
h1 { margin-bottom: 6px; }
.status { color: #65e6a2; margin-bottom: 20px; }
.panel {
  max-width: 900px;
  margin: auto;
}
img {
  width: 100%;
  height: auto;
  background: #000;
  border: 1px solid #3d4a56;
  border-radius: 12px;
}
.note { color: #bdc8d1; font-size: 14px; }
</style>
</head>
<body>
<div class="panel">
  <h1>Smart Agrobot</h1>
  <div class="status">● Camera dashboard</div>
  <img src="/video_feed" alt="Waiting for Pi Camera feed">
  <p class="note">
    Live feed from Raspberry Pi Camera. YOLO detection runs on the Pi.
  </p>
</div>
</body>
</html>"""
DASHBOARD_HTML = DASHBOARD_HTML.encode("utf-8")

class CameraDashboardHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/":
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(DASHBOARD_HTML)))
            self.end_headers()
            self.wfile.write(DASHBOARD_HTML)

        elif self.path == "/video_feed":
            self.send_response(200)
            self.send_header(
                "Content-Type",
                "multipart/x-mixed-replace; boundary=frame"
            )
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()

            try:
                while True:
                    with frame_lock:
                        jpeg = latest_jpeg

                    if jpeg is None:
                        time.sleep(0.05)
                        continue

                    self.wfile.write(b"--frame\r\n")
                    self.wfile.write(b"Content-Type: image/jpeg\r\n")
                    self.wfile.write(
                        f"Content-Length: {len(jpeg)}\r\n\r\n".encode()
                    )
                    self.wfile.write(jpeg)
                    self.wfile.write(b"\r\n")
                    time.sleep(0.05)

            except (BrokenPipeError, ConnectionResetError, OSError):
                pass

        else:
            self.send_error(404)

    def log_message(self, format, *args):
        pass


def start_camera_dashboard():
    server = ThreadingHTTPServer(
        ("0.0.0.0", 8080),
        CameraDashboardHandler
    )
    server.daemon_threads = True
    threading.Thread(
        target=server.serve_forever,
        daemon=True
    ).start()
    print("Camera dashboard available on port 8080")

MODEL_PATH = "/home/shaheed/agrobot/best.pt"
ESP32_IP = "10.60.191.13"
ESP32_PORT = 80

REQUIRED_FRAMES = 3

IMAGE_WIDTH = 640
IMAGE_HEIGHT = 480
IMAGE_SIZE = 320
CONFIDENCE = 0.50
WEED_CLASS_ID = 3

REARM_FRAMES = 6

SOCKET_TIMEOUT = 5
RECONNECT_INTERVAL = 5
PING_INTERVAL = 1
EVENT_RETRY_INTERVAL = 5


def recv_line(connection):
    data = bytearray()

    while len(data) < 256:
        char = connection.recv(1)

        if not char:
            raise ConnectionError(
                "ESP32 closed connection before replying"
            )

        if char == b"\n":
            return data.decode(
                "utf-8", errors="replace"
            ).strip()

        if char != b"\r":
            data.extend(char)

    raise ConnectionError("ESP32 reply too long")


ASYNC_STATUS_REPLIES = {
    "OK: ARM RETURNED HOME",
    "OK: FORWARD RESUMED",
    "OK: CUTTER AUTO-OFF",
}


def send_command(connection, command, expected):
    if isinstance(expected, str):
        expected_replies = (expected,)
    else:
        expected_replies = tuple(expected)

    connection.sendall((command + "\n").encode())
    print("Sent:", command)

    for _ in range(8):
        reply = recv_line(connection)
        print("ESP32 reply:", repr(reply))

        if reply in expected_replies:
            return reply

        if reply in ASYNC_STATUS_REPLIES:
            print("ESP32 async status:", repr(reply))
            continue

        raise ConnectionError(
            f"{command}: expected {expected_replies!r}, got {reply!r}"
        )

    raise ConnectionError(
        f"{command}: timed out waiting for {expected_replies!r}"
    )


def connect_esp32():
    connection = socket.create_connection(
        (ESP32_IP, ESP32_PORT),
        timeout=SOCKET_TIMEOUT
    )
    connection.settimeout(SOCKET_TIMEOUT)

    print(f"Connected to ESP32: {ESP32_IP}:{ESP32_PORT}")

    try:
        print("ESP32 greeting:", repr(recv_line(connection)))
    except socket.timeout:
        print("No greeting received.")

    return connection


def main():
    global latest_jpeg
    print("SMART AGROBOT - AUTOMATIC MOVEMENT")
    print("Loading YOLO model...")

    model = YOLO(MODEL_PATH)
    print("Model classes:", model.names)

    if (
        WEED_CLASS_ID not in model.names
        or model.names[WEED_CLASS_ID] != "weed"
    ):
        raise RuntimeError(
            f"Expected weed at class ID {WEED_CLASS_ID}; "
            f"got {model.names}"
        )

    print("Starting Pi Camera...")
    camera = Picamera2()
    camera.configure(
        camera.create_video_configuration(
            main={
                "size": (IMAGE_WIDTH, IMAGE_HEIGHT),
                "format": "RGB888"
            }
        )
    )
    camera.start()
    time.sleep(2)
    print("Pi Camera started.")
    start_camera_dashboard()

    connection = None
    next_connect = 0.0
    next_ping = 0.0
    next_event_retry = 0.0

    consecutive = 0
    absent = 0
    weed_confirmed = False
    event_reported = False

    # Unknown after startup/reconnection so desired command is resent.
    motion_state = None

    print("Monitoring for weed.")
    print("Movement follows detection state.")
    print("Cutter commands are disabled.")

    try:
        while True:
            now = time.monotonic()

            # Maintain ESP32 connection.
            if connection is None and now >= next_connect:
                try:
                    connection = connect_esp32()
                    motion_state = None
                    next_ping = time.monotonic() + PING_INTERVAL
                except (OSError, ConnectionError, socket.timeout) as error:
                    print("ESP32 connection failed:", error)
                    connection = None
                    next_connect = (
                        time.monotonic() + RECONNECT_INTERVAL
                    )

            # Run YOLO on the current camera frame.
            frame = camera.capture_array()

            # Detect only the weed class.
            results = model.predict(
                source=frame,
                imgsz=IMAGE_SIZE,
                conf=CONFIDENCE,
                classes=[WEED_CLASS_ID],
                verbose=False
            )

            # Draw only weed detections on the live dashboard.
            if results:
                dashboard_frame = results[0].plot(
                    labels=True,
                    conf=True,
                    boxes=True
                )
            else:
                dashboard_frame = cv2.cvtColor(
                    frame, cv2.COLOR_RGB2BGR
                )

            ok, encoded = cv2.imencode(
                ".jpg",
                dashboard_frame,
                [cv2.IMWRITE_JPEG_QUALITY, 75]
            )

            if ok:
                with frame_lock:
                    latest_jpeg = encoded.tobytes()

            weed_detected = False
            best_confidence = 0.0

            for result in results:
                if result.boxes is None:
                    continue

                for box in result.boxes:
                    class_id = int(box.cls[0].item())
                    score = float(box.conf[0].item())

                    if (
                        class_id == WEED_CLASS_ID
                        and score >= CONFIDENCE
                    ):
                        weed_detected = True
                        best_confidence = max(best_confidence, score)

            # Confirm only after the required consecutive frames.
            if weed_detected:
                consecutive += 1
                absent = 0

                if consecutive == 1:
                    print(
                        f"Weed candidate confidence={best_confidence:.2f}"
                    )

                if consecutive >= REQUIRED_FRAMES and not weed_confirmed:
                    weed_confirmed = True
                    event_reported = False
                    next_event_retry = 0.0
                    print("WEED_EVENT_CONFIRMED")

            else:
                consecutive = 0

                if weed_confirmed:
                    absent += 1

                    if absent >= REARM_FRAMES:
                        weed_confirmed = False
                        event_reported = False
                        absent = 0
                        print("Detection cleared; ready for next event.")
                else:
                    absent = 0

            # Send commands only over an active connection.
            if connection is not None:
                try:
                    now = time.monotonic()

                    if weed_confirmed:
                        # Weed confirmed: halt before reporting.
                        if motion_state != "HALT":
                            send_command(
                                connection, "HALT", "OK: HALT"
                            )
                            motion_state = "HALT"
                            print("Motion halted: weed confirmed.")

                        # Report each confirmed weed event once.
                        if (
                            not event_reported
                            and time.monotonic() >= next_event_retry
                        ):
                            send_command(
                                connection,
                                "WEED_DETECTED",
                                (
                                    "OK: WEED_DETECTED",
                                    "OK: WEED_DETECTED; ARM ACTIVATED",
                                    "OK: ARM CYCLE ALREADY ACTIVE",
                                )
                            )
                            event_reported = True
                            print("Weed event acknowledged.")

                    else:
                        # No confirmed weed: start/resume forward gait.
                        if motion_state != "FORWARD":
                            send_command(
                                connection,
                                "F",
                                (
                                    "OK: FORWARD",
                                    "OK: FORWARD QUEUED",
                                    "OK: FORWARD RESUMED",
                                )
                            )
                            motion_state = "FORWARD"
                            print("No confirmed weed: forward gait.")


                    # Heartbeat helps maintain the connection.
                    now = time.monotonic()
                    if now >= next_ping:
                        send_command(connection, "PING", "PONG")
                        next_ping = (
                            time.monotonic() + PING_INTERVAL
                        )

                except (OSError, ConnectionError, socket.timeout) as error:
                    print("ESP32 communication error:", error)

                    try:
                        connection.close()
                    except OSError:
                        pass

                    connection = None
                    motion_state = None
                    next_connect = (
                        time.monotonic() + RECONNECT_INTERVAL
                    )
                    next_event_retry = (
                        time.monotonic() + EVENT_RETRY_INTERVAL
                    )

    except KeyboardInterrupt:
        print("Stopping detection.")

    finally:
        if connection is not None:
            try:
                connection.close()
            except OSError:
                pass

        try:
            camera.stop()
            camera.close()
        except Exception:
            pass

        print("Camera and connection closed.")


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print("FATAL ERROR:", error)
        traceback.print_exc()
        raise
