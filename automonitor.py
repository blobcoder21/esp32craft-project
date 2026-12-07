import serial
import time
import sys

PORT = "/dev/ttyACM0"
BAUD = 115200
CAPTURE_SECONDS = 30
POST_WAIT_SECONDS = 2


def read_for(ser, duration):
    end_time = time.time() + duration
    while time.time() < end_time:
        line = ser.readline()
        if line:
            print(line.decode("utf-8", errors="replace"), end="", flush=True)


def main():
    # Set dtr/rts before opening so Linux doesn't inadvertently reset the ESP32
    ser = serial.Serial()
    ser.port = PORT
    ser.baudrate = BAUD
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False

    try:
        ser.open()
    except serial.SerialException as e:
        print(f"Failed to open {PORT}: {e}", file=sys.stderr)
        sys.exit(1)

    try:
        # Optional: uncomment if you want a clean hardware reset before starting
        ser.rts = True
        time.sleep(0.1)
        ser.rts = False
        time.sleep(0.5)

        ser.reset_input_buffer()

        print("\n Enable greedy meshing", flush=True)
        ser.write(b"m")
        ser.flush()

        read_for(ser, CAPTURE_SECONDS)

        print("\n Disable greedy meshing", flush=True)
        ser.write(b"m")
        ser.flush()

        read_for(ser, POST_WAIT_SECONDS)
    finally:
        ser.close()


if __name__ == "__main__":
    main()
