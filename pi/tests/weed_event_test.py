import time
from picamera2 import Picamera2
from ultralytics import YOLO

MODEL_PATH = "/home/shaheed/agrobot/best.pt"
CONFIDENCE = 0.50
REQUIRED_FRAMES = 3
REARM_FRAMES = 5

camera = None

try:
    print("Loading trained model...", flush=True)
    model = YOLO(MODEL_PATH)
    print("Classes:", model.names, flush=True)

    camera = Picamera2()
    camera.configure(
        camera.create_video_configuration(
            main={"size": (640, 480), "format": "RGB888"}
        )
    )
    camera.start()
    time.sleep(2)

    weed_count = 0
    absent_count = 0
    event_active = False

    print("Stable weed detection test started.", flush=True)
    print("No ESP32 commands or robot movement.", flush=True)
    print("Press Ctrl+C to stop.\n", flush=True)

    while True:
        frame = camera.capture_array()
        result = model.predict(
            source=frame,
            imgsz=320,
            conf=CONFIDENCE,
            device="cpu",
            verbose=False
        )[0]

        weed_confidences = []

        for box in result.boxes:
            class_id = int(box.cls[0])
            label = str(model.names[class_id]).lower()
            conf = float(box.conf[0])

            if label == "weed":
                weed_confidences.append(conf)

        if weed_confidences:
            weed_count += 1
            absent_count = 0
            best_conf = max(weed_confidences)

            print(
                f"Weed visible | confidence={best_conf:.2f} "
                f"| consecutive frames={weed_count}",
                flush=True
            )

            if weed_count >= REQUIRED_FRAMES and not event_active:
                event_active = True
                print(
                    "WEED_EVENT_CONFIRMED (local test only)",
                    flush=True
                )
        else:
            weed_count = 0

            if event_active:
                absent_count += 1
                if absent_count >= REARM_FRAMES:
                    event_active = False
                    absent_count = 0
                    print("Detection cleared; ready for next event.", flush=True)

except KeyboardInterrupt:
    print("\nTest stopped.", flush=True)

except Exception as error:
    print("Error:", error, flush=True)

finally:
    if camera is not None:
        camera.stop()
        print("Camera stopped.", flush=True)
