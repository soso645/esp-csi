# Wi-Fi CSI

Detects movement through walls using Wi-Fi CSI (Channel State Information), with
one ESP32 and a normal router, and combines it with camera body tracking.

- `wifi_motion.ino`: ESP32 firmware. It pings the router and measures how the
  replies are distorted (CSI). Moving bodies change that distortion.
- `camera/`: a local web page that tracks your body with a webcam. When you
  leave the picture, it draws a guess of where you went.

## ESP32

1. Install the ESP32 boards package (tested with 4.0.0) and upload
   `wifi_motion.ino`. It has been run on an ESP32-D0WD-V3.
2. Join the `ESP32-Motion-Setup` hotspot. Its password is `SETUP_PASS` in the
   sketch. Enter your 2.4 GHz Wi-Fi details on the page that opens.
3. Open http://motion.local. Stay out of the area while it calibrates.

Hold BOOT for 3 seconds to erase the saved Wi-Fi details.

## Camera page

    python3 camera/server.py

Open http://localhost:8765. It needs Python 3 and no extra packages. The page
downloads the MediaPipe tracking model, so it needs internet access.

Record "still", "arms only" and "walking" to set the triggers. "Show on phone"
shares the live view on your home network through a random link.

## Limits

One ESP32 measures how much the signal changes, not where you are. The green
skeleton is tracked by the camera. The dashed orange figure is an estimate.
