import time
from picamera2 import Picamera2
from ultralytics import YOLO

MODEL_PATH = "/home/shaheed/agrobot/yolo11n.pt"

print("Loading YOLO11n...", flush=True)
model = YOLO(MODEL_PATH)

print("Starting Pi Camera...", flush=True)
camera = Picamera2()
camera.configure(camera.create_video_configuration(
    main={"size": (640, 480), "format": "RGB888"}
))
camera.start()
time.sleep(2)

print("Live detection running. Stop with Ctrl+C.", flush=True)

try:
    while True:
        frame = camera.capture_array()
        results = model.predict(
            source=frame,
            imgsz=320,
            device="cpu",
            verbose=False
        )
        boxes = results[0].boxes
        if len(boxes):
            for box in boxes:
                cls_id = int(box.cls[0])
                conf = float(box.conf[0])
                print(f"{model.names[cls_id]}: {conf:.2f}", flush=True)
        else:
            print("No objects detected", flush=True)
except KeyboardInterrupt:
    print("Stopping detection...", flush=True)
finally:
    camera.stop()
    print("Camera stopped.", flush=True)
