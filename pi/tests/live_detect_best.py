import time
from picamera2 import Picamera2
from ultralytics import YOLO

MODEL_PATH = "/home/shaheed/agrobot/best.pt"
CONFIDENCE = 0.40

camera = None

try:
    print("Loading trained Smart Agrobot model...", flush=True)
    model = YOLO(MODEL_PATH)
    print("Model classes:", model.names, flush=True)

    print("Starting Pi Camera...", flush=True)
    camera = Picamera2()
    camera.configure(
        camera.create_video_configuration(
            main={"size": (640, 480), "format": "RGB888"}
        )
    )
    camera.start()
    time.sleep(2)

    print("\nDetection test running. No robot movement.", flush=True)
    print("Stop with Ctrl+C.\n", flush=True)

    while True:
        frame = camera.capture_array()

        results = model.predict(
            source=frame,
            imgsz=320,
            conf=CONFIDENCE,
            device="cpu",
            verbose=False
        )

        boxes = results[0].boxes

        if len(boxes) == 0:
            print("No objects detected", flush=True)
            continue

        for box in boxes:
            cls_id = int(box.cls[0])
            conf = float(box.conf[0])
            label = model.names[cls_id]

            print(
                f"Detected: {label} | Confidence: {conf:.2f}",
                flush=True
            )

except KeyboardInterrupt:
    print("\nDetection test stopped.", flush=True)

except Exception as e:
    print(f"\nError: {e}", flush=True)

finally:
    if camera is not None:
        camera.stop()
        print("Camera stopped.", flush=True)
