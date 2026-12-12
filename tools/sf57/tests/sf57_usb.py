"""CDC ACM tests. Requires the usbtest build and both board USB ports."""
import sys
import time
import threading
from pathlib import Path

root = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from sf57_test import identify, command, require_port

def find_endpoint():
    from serial.tools import list_ports
    for attempt in range(30):
        ports = [p.device for p in list_ports.comports()
                 if (p.vid, p.pid) == (0x38f4, 0x1002) and "SF32LB57CDC" in p.description]
        if len(ports) == 1:
            return ports[0]
        time.sleep(0.25)
    raise RuntimeError("Expected exactly one SF32LB57CDC endpoint")


def transfer(console, endpoint, lengths):
    import serial
    with serial.Serial(endpoint, 115200, timeout=0.4, write_timeout=2, exclusive=True) as data:
        time.sleep(0.3)
        for length in lengths:
            block = bytes(65 + i % 26 for i in range(length))
            sender = threading.Timer(0.75, data.write, (block,))
            sender.start()
            try:
                response = command(console, f"usbrx {length} 2600")
            finally:
                sender.join()
            expected = "usbrx ascii: " + block.decode() + "\n"
            if expected not in response or f"usbrx: {length} bytes" not in response:
                raise RuntimeError(f"CDC OUT mismatch {length}")
            print(f"PASS CDC OUT {length}")
        command(console, "set sf57z " + "Z" * 32)
        for length in (1, 63, 64, 65, 128, 256):
            payload = "Z" * length
            data.reset_input_buffer()
            arg = "${sf57z}" * (length // 32) + "Z" * (length % 32)
            if length == 256:
                command(console, "set sf57q ${sf57z}${sf57z}")
                arg = "${sf57q}" * 4
            command(console, f"printf {arg} > /dev/ttyACM0")
            response = data.read(length + 1)
            if response != payload.encode():
                raise RuntimeError(f"CDC IN mismatch {length}, got {response!r}")
            print(f"PASS CDC IN {length}")
        command(console, "unset sf57z")
        command(console, "unset sf57q")


if __name__ == "__main__":
    port = require_port()
    import serial
    image = (root / "cmake_out/sf57-usbtest/images/hcpu.bin").read_bytes()
    uart = serial.Serial(None, 1000000, timeout=.1, write_timeout=1, exclusive=True)
    uart.port = port
    uart.rts = uart.dtr = False
    with uart:
        for n in range(2):
            if n:
                command(uart, "reboot", "SF57 USB: usbdev ready")
            identify(uart, image)
            endpoint = find_endpoint()
            print(f"CDC enumeration {n+1}: {endpoint}")
            transfer(uart, endpoint, (1, 63, 64, 65, 128, 256))
    print("PASS CDC bidirectional")
