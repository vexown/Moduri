"""
server_TCP.py

Command server for Moduri units. Several units can be connected at the same time. They are told
apart by IP address, and a message only goes to the unit you selected, never to whichever one
happened to connect first. The selection is kept when the unit reboots and reconnects.

Usage:
    python3 server_TCP.py [listen_ip] [port]

Commands:
    list          show the connected units
    use <ip>      select a unit, the last number of its IP is enough (e.g. "use 50")
    quit          stop the server
    anything else is sent to the selected unit (e.g. "cmd:6", the commands are in WiFi_Common.h)

Requires Python 3, standard library only.
"""

import socket
import sys
import threading

# Where the units connect to: REMOTE_TCP_SERVER_IP_ADDRESS and TCP_PORT in
# UnitApplication/Pico2_W/Application/WiFi/Include/WiFi_Common.h
DEFAULT_HOST = "192.168.50.194"
DEFAULT_PORT = 8080

# Pragmatic values, not limits of the protocol
MAX_WAITING_CONNECTIONS = 8
RECEIVE_SIZE_BYTES = 1024


class CommandServer:
    def __init__(self, host, port):
        self.host = host
        self.port = port
        self.units = {}         # IP address -> socket
        self.selected = None    # IP address of the selected unit
        self.lock = threading.Lock()

    def run(self):
        """Accept units in the background and handle user input until 'quit' or Ctrl+C"""
        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind((self.host, self.port))
        server.listen(MAX_WAITING_CONNECTIONS)
        print(f"Listening on {self.host}:{self.port}. Commands: list, use <ip>, quit")

        threading.Thread(target=self.accept_units, args=(server,), daemon=True).start()
        self.command_loop()

    def accept_units(self, server):
        while True:
            try:
                unit, (ip, _) = server.accept()
            except OSError:
                return
            with self.lock:
                previous = self.units.get(ip)
                self.units[ip] = unit
            if previous:
                previous.close()    # the unit rebooted without closing its old connection
            print(f"\n[{ip}] connected", flush=True)
            threading.Thread(target=self.receive_messages, args=(ip, unit), daemon=True).start()

    def receive_messages(self, ip, unit):
        """Print everything one unit sends until it disconnects"""
        while True:
            try:
                data = unit.recv(RECEIVE_SIZE_BYTES)
            except OSError:
                data = b""
            if not data:
                break
            print(f"\n[{ip}] {data.decode('utf-8', 'replace').rstrip()}", flush=True)

        with self.lock:
            if self.units.get(ip) is not unit:
                return      # already replaced by a newer connection from the same unit
            del self.units[ip]
        unit.close()
        print(f"\n[{ip}] disconnected", flush=True)

    def command_loop(self):
        while True:
            try:
                text = input(f"[{self.selected or 'no unit selected'}] > ").strip()
            except (EOFError, KeyboardInterrupt):
                break
            if text.lower() == "quit":
                break
            if text == "list":
                self.list_units()
            elif text.startswith("use "):
                self.select_unit(text[4:].strip())
            elif text:
                self.send_message(text)

    def list_units(self):
        with self.lock:
            ips = sorted(self.units)
        for ip in ips:
            print(f"  {'->' if ip == self.selected else '  '} {ip}")
        if not ips:
            print("  no units connected")

    def select_unit(self, text):
        """Select a unit by its full IP address or by the last number of it"""
        with self.lock:
            matches = [ip for ip in self.units if text in (ip, ip.split(".")[-1])]
        if len(matches) == 1:
            self.selected = matches[0]
        else:
            print(f"Selection not changed: '{text}' matches {len(matches)} connected units")
            self.list_units()

    def send_message(self, text):
        if self.selected is None:
            print("Nothing sent: select a unit first (list, use <ip>)")
            return
        with self.lock:
            unit = self.units.get(self.selected)
        if unit is None:
            print(f"Nothing sent: {self.selected} is not connected")
            return
        try:
            unit.sendall(text.encode("utf-8"))
            print(f"Sent to {self.selected}: {text}")
        except OSError as error:
            print(f"Sending to {self.selected} failed: {error}")


if __name__ == "__main__":
    host = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_HOST
    port = int(sys.argv[2]) if len(sys.argv) > 2 else DEFAULT_PORT
    CommandServer(host, port).run()
