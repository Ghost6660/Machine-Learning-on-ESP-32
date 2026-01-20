# ESP32 Rock Paper Scissors Camera

This project uses an ESP32-S3 and an ArduCAM OV5642 to capture images for a Rock Paper Scissors game.

## Features
- **Live Streaming**: Connect to the ESP32's WiFi Access Point (`ESP32-Camera`) and visit `http://192.168.4.1` to see the camera stream.
- **Decoupled Camera Interface**: The `ICamera` interface allows for easy integration with ML models in the future.
- **Clean Architecture**: Redundant code has been removed.

## Hardware Setup
- **Board**: ESP32-S3 DevKitM-1
- **Camera**: ArduCAM 5MP Plus OV5642 (SPI)
- **Connections**:
    - CS: GPIO 10
    - MOSI: GPIO 11
    - MISO: GPIO 13
    - SCK: GPIO 12
    - SDA: GPIO 4
    - SCL: GPIO 5
    - VCC: 3.3V or 5V (depending on shield)
    - GND: GND

## How to Run
1. Build and upload the code using PlatformIO.
2. Open the Serial Monitor (115200 baud) to see debug output.
3. Connect your computer or phone to the WiFi network `ESP32-Camera` with password `password123`.
4. Open a web browser and go to `http://192.168.4.1`.

## Future ML Integration
The `ArduCAMDriver` implements the `ICamera` interface. You can call `camera.getFrame()` to get a `FrameBuffer` struct containing the raw image data, which can be passed to an ML inference engine.
