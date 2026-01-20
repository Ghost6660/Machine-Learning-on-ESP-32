#!/usr/bin/env python3
"""
Frame Viewer - Display JPEG frames from ESP32-S3 ArduCAM

Usage:
    python frame_viewer.py <serial_port> [mode] [folder]
    
Modes:
    loop     - Auto-capture every 1 second and save to folder (default)
    single   - Manual capture with 's' key, no auto-save
    
Examples:
    python frame_viewer.py /dev/tty.usbserial-XXX              # loop mode, saves to 'frames/'
    python frame_viewer.py /dev/tty.usbserial-XXX loop rock    # loop mode, saves to 'rock/'
    python frame_viewer.py /dev/tty.usbserial-XXX single       # single shot mode
    python frame_viewer.py COM3 loop scissors                  # Windows example

Requires:
    pip install pyserial pillow opencv-python
"""

import sys
import serial
import io
import time
import os
from PIL import Image
import cv2
import numpy as np

# Default settings
DEFAULT_OUTPUT_FOLDER = "frames"
DEFAULT_MODE = "loop"

HEX_CHARS = set("0123456789ABCDEFabcdef")

def find_jpeg_in_hex(hex_data: str) -> bytes:
    """Convert hex string to bytes and find JPEG markers"""
    try:
        # Clean up the hex string
        clean_hex = hex_data.replace('\n', '').replace(' ', '').replace('\r', '')
        
        # Check if hex string is valid
        if len(clean_hex) % 2 != 0:
            print(f"    Warning: odd hex length ({len(clean_hex)}), trimming last char")
            clean_hex = clean_hex[:-1]
        
        data = bytes.fromhex(clean_hex)
        
        # Find JPEG markers
        start = data.find(b'\xff\xd8')
        end = data.rfind(b'\xff\xd9')
        
        if start != -1 and end != -1 and end > start:
            jpeg_data = data[start:end+2]
            return jpeg_data
        else:
            print(f"    No valid JPEG markers found (start={start}, end={end})")
            print(f"    First 16 bytes: {data[:16].hex()}")
    except Exception as e:
        print(f"    Decode error: {e}")
    return None


def looks_like_hex(line: str) -> bool:
    if not line:
        return False
    # allow whitespace-stripped hex strings only
    return all(c in HEX_CHARS for c in line)

def display_jpeg(jpeg_data: bytes, window_name: str = "ESP32 Camera"):
    """Display JPEG image using OpenCV"""
    try:
        nparr = np.frombuffer(jpeg_data, np.uint8)
        img = cv2.imdecode(nparr, cv2.IMREAD_COLOR)
        if img is not None:
            cv2.imshow(window_name, img)
            cv2.waitKey(1)
            return True
    except Exception as e:
        print(f"Error displaying image: {e}")
    return False

def main():
    if len(sys.argv) < 2:
        print("Usage: python frame_viewer.py <serial_port> [mode] [folder]")
        print("Modes: loop (auto-capture every 1s), single (manual with 's')")
        print("Example: python frame_viewer.py /dev/tty.usbserial-0001 loop rock")
        print("Example: python frame_viewer.py /dev/tty.usbserial-0001 single")
        sys.exit(1)
    
    port = sys.argv[1]
    mode = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_MODE
    output_folder = sys.argv[3] if len(sys.argv) > 3 else DEFAULT_OUTPUT_FOLDER
    
    if mode not in ("loop", "single"):
        print(f"Invalid mode '{mode}'. Use 'loop' or 'single'.")
        sys.exit(1)
    
    baud = 921600  # Match ESP32 baud rate for faster transfer
    
    print(f"Connecting to {port} at {baud} baud...")
    print(f"Mode: {mode}")
    if mode == "loop":
        print(f"Output folder: {output_folder}/")
    
    try:
        ser = serial.Serial(port, baud, timeout=0.5)
        ser.reset_input_buffer()
        time.sleep(2)  # Wait for ESP32 to reset
        
        print("Connected!")
        print("-" * 50)
        if mode == "loop":
            print("Mode: AUTO-CAPTURE (every 1 second)")
            print("  Press 'q' to quit")
        else:
            print("Mode: SINGLE SHOT")
            print("  Press 's' or ENTER to capture")
            print("  Press 'q' to quit")
        print("-" * 50)
        
        # Send initial capture command
        if mode == "loop":
            print("\n>>> Starting auto-capture...")
        else:
            print("\n>>> Ready. Press 's' or ENTER to capture.")
        ser.write(b's')
        
        raw_buffer = b""  # Accumulate raw bytes
        collecting = False
        frame_count = 0
        last_capture_time = time.time()
        auto_capture_interval = 1.0  # Capture every 1 second
        
        import select
        import sys as system
        
        while True:
            # Auto-capture every 1 second (only in loop mode)
            if mode == "loop":
                current_time = time.time()
                if current_time - last_capture_time >= auto_capture_interval:
                    print(">>> Auto-capturing...")
                    ser.write(b's')
                    last_capture_time = current_time
            
            # Read all available data at once
            if ser.in_waiting:
                # Read all available bytes
                raw_buffer += ser.read(ser.in_waiting)
                
                # Process complete lines from the buffer
                while b'\n' in raw_buffer:
                    line_bytes, raw_buffer = raw_buffer.split(b'\n', 1)
                    try:
                        line = line_bytes.decode('utf-8', errors='ignore').strip()
                    except:
                        continue
                    
                    if not line:
                        continue
                    
                    # Truncate long hex lines for display
                    if len(line) > 100 and looks_like_hex(line):
                        print(f"< [hex data: {len(line)} chars]")
                    else:
                        print(f"< {line}")
                    
                    # Start collecting on FRAME_BEGIN
                    if line == "FRAME_BEGIN":
                        collecting = True
                        hex_buffer = ""
                        print(">>> Collecting frame data...")
                        continue
                    
                    # Skip the "JPEG Frame:" marker line
                    if line == "JPEG Frame:":
                        continue
                    
                    # End collecting on FRAME_END or ---END---
                    if line in ("FRAME_END", "---END---"):
                        if collecting and hex_buffer:
                            collecting = False
                            print(f">>> Got {len(hex_buffer)} hex chars")
                            jpeg = find_jpeg_in_hex(hex_buffer)
                            if jpeg:
                                frame_count += 1
                                print(f">>> Found JPEG: {len(jpeg)} bytes")
                                # Save to file only in loop mode
                                if mode == "loop":
                                    os.makedirs(output_folder, exist_ok=True)
                                    filename = os.path.join(output_folder, f"frame_{frame_count:03d}.jpg")
                                    with open(filename, "wb") as f:
                                        f.write(jpeg)
                                    print(f">>> Saved to {filename}")
                                if display_jpeg(jpeg):
                                    print(">>> Displayed in window")
                                # In single mode, prompt for next action
                                if mode == "single":
                                    print("\n>>> Press 's' or ENTER to capture again, 'q' to quit")
                            else:
                                print(">>> No valid JPEG found in data")
                                # Debug: show first and last 32 chars
                                print(f"    First 64 chars: {hex_buffer[:64]}")
                                print(f"    Last 64 chars: {hex_buffer[-64:]}")
                            hex_buffer = ""
                        continue
                    
                    # Collect hex data
                    if collecting and looks_like_hex(line):
                        hex_buffer += line
            
            # Check for keyboard input (non-blocking on Unix)
            try:
                import select
                if select.select([sys.stdin], [], [], 0.01)[0]:
                    user_input = sys.stdin.readline().strip().lower()
                    if user_input == 'q':
                        break
                    else:
                        print(">>> Sending capture command...")
                        ser.write(b's')
            except:
                # On Windows or if select doesn't work, just use timeout
                pass
            
            # Allow OpenCV window to update
            key = cv2.waitKey(10) & 0xFF
            if key == ord('q'):
                break
            elif key == ord('c') or key == 13:  # 'c' or Enter
                # Send capture command
                ser.write(b's')
                print(">>> Sent capture command")
                
    except serial.SerialException as e:
        print(f"Serial error: {e}")
    except KeyboardInterrupt:
        print("\nExiting...")
    finally:
        cv2.destroyAllWindows()

if __name__ == "__main__":
    main()
