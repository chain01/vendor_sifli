"""Optional QuickApp Wi-Fi test. Never save or echo a passphrase."""
import getpass
import os
import re
import secrets
import socket
import threading
import time


def _receive(uart, marker, seconds):
    raw = bytearray()
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        raw.extend(uart.read(4096))
        if marker in raw:
            return bytes(raw)
    raise SystemExit("FAIL  Wi-Fi 串口操作超时")


def _send(uart, data):
    for byte in data + b"\r":
        uart.write(bytes([byte]))
        time.sleep(.02)


def _associate(uart, ssid, command):
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,32}", ssid):
        raise SystemExit("自动配网仅支持 ASCII 字母、数字、点、横线及下划线组成的 SSID")
    # Refuse noninteractive getpass fallbacks which could echo a key to tee.
    try:
        with open("/dev/tty", "rb", buffering=0) as tty:
            if not os.isatty(tty.fileno()):
                raise OSError
    except OSError:
        raise SystemExit("请在交互终端输入 Wi-Fi 密码")
    key = getpass.getpass("Wi-Fi password (hidden): ").encode("utf-8")
    if not 8 <= len(key) <= 63 or any(x < 32 or x == 127 for x in key):
        raise SystemExit("无效的 Wi-Fi 密码格式")
    _send(uart, b"wifictl connect " + ssid.encode("ascii"))
    prompt = _receive(uart, b"Password: ", 5)
    if not prompt.endswith(b"Password: ") or b"nsh>" in prompt:
        raise SystemExit("未检测到板端隐藏输入提示，未发送密码")
    _send(uart, key)
    del key
    # Do not include raw association output, BSSID or AP name in the log.
    response = _receive(uart, b"nsh> ", 145)
    ip = re.search(rb"(?m)^IPv4=([0-9.]+) ", response)
    if not ip or ip[1] == b"0.0.0.0" or b"Wi-Fi link=connected" not in response:
        status = re.search(rb"(?:DHCP|connection|setup) failed \((-?\d+)\)", response)
        # At this point NSH has returned. Never type a command into an
        # incomplete password prompt, even when the host test is interrupted.
        if b"Wi-Fi link=connected" in response or b"DHCP failed" in response:
            command(uart, "wifictl disconnect", "Wi-Fi disconnected", timeout=35)
        raise SystemExit("FAIL  Wi-Fi 关联或 DHCP 失败 " + (status[1].decode() if status else ""))
    print("PASS  Wi-Fi 关联与 DHCP")
    return ip[1].decode()


def _serve(server, peer, path, payload, served):
    while True:
        try:
            client, addr = server.accept()
        except OSError:
            return
        with client:
            if addr[0] != peer:
                continue
            client.settimeout(3)
            try:
                headers = bytearray()
                while b"\r\n\r\n" not in headers and len(headers) < 4096:
                    block = client.recv(1024)
                    if not block:
                        break
                    headers.extend(block)
                if not headers.startswith(b"GET " + path.encode() + b" HTTP/1."):
                    continue
                client.sendall(b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: text/plain\r\n"
                               b"Content-Length: %d\r\n\r\n" % len(payload) + payload)
                served.set()
            except OSError:
                return
            break


def wifi_check(uart, ssid, command, tap="epdinput"):
    """Try a fresh connection and GET through the board's actual JS fetch."""
    command(uart, "wifictl status", "Wi-Fi link=disconnected")
    peer = _associate(uart, ssid, command)
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
            route.connect((peer, 80))
            local = route.getsockname()[0]
        served = threading.Event()
        path = "/sf57-" + secrets.token_hex(4)
        payload = b"SF57-" + secrets.token_hex(12).encode()
        with socket.socket() as server:
            server.bind((local, 0))
            server.listen(2)
            server.settimeout(15)
            runner = threading.Thread(target=_serve, daemon=True,
                                      args=(server, peer, path, payload, served))
            runner.start()
            url = f"http://{local}:{server.getsockname()[1]}{path}"
            command(uart, "setprop persist.global.sf57url " + url)
            try:
                command(uart, f"{tap} tap 195 352", f"{tap}: PASS tap")
                if not served.wait(7):
                    command(uart, "getprop persist.global.sf57net")
                    raise SystemExit("FAIL  未收到板端 HTTP GET，请检查两端网络连通性")
                time.sleep(.6)
                command(uart, "getprop persist.global.sf57net",
                        rf"^PASS EXTERNAL 200 {len(payload)}B$")
                print("PASS  JS 通过 Wi-Fi 请求本机临时 HTTP 服务并核对状态和响应长度")
                test_url = os.environ.get("SF57_QA_HTTP_URL")
                if test_url:
                    # Only non-sensitive public test URLs. NSH lines are 80 bytes.
                    if len(test_url) > 47 or not re.fullmatch(
                            r"http://[A-Za-z0-9._-]+(:[0-9]+)?(/[A-Za-z0-9._/-]*)?", test_url):
                        raise SystemExit("仅支持 47 字节以内的 HTTP 测试地址，不支持参数")
                    command(uart, "setprop persist.global.sf57url " + test_url)
                    # The first request is also EXTERNAL. Clear its PASS
                    # before waiting for the second asynchronous JS callback.
                    command(uart, "setprop persist.global.sf57net PENDING")
                    command(uart, "getprop persist.global.sf57net", r"^PENDING$")
                    command(uart, f"{tap} tap 195 352", f"{tap}: PASS tap")
                    for _ in range(8):
                        response = command(uart, "getprop persist.global.sf57net")
                        if re.search(r"^PASS EXTERNAL 2\d\d \d+B$", response, re.M):
                            break
                        if re.search(r"^FAIL ", response, re.M):
                            raise SystemExit("FAIL  外部 HTTP 测试未通过")
                        time.sleep(.5)
                    else:
                        raise SystemExit("FAIL  外部 HTTP 测试超时")
            finally:
                command(uart, "setprop persist.global.sf57url http://127.0.0.1:18080/sf57")
    finally:
        command(uart, "wifictl disconnect", "Wi-Fi disconnected", timeout=35)
        time.sleep(2)
        command(uart, "wifictl status", "Wi-Fi link=disconnected")
