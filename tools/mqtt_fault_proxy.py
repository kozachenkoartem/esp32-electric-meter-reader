"""Временный TCP-релей для проверки отказа MQTT одного TEST-устройства, не второй брокер."""
import argparse
import select
import socket
import threading
import time


class TcpFaultProxy:
    def __init__(self, host="127.0.0.1", port=1884, target_host="127.0.0.1", target_port=1883):
        self.host, self.port = host, port
        self.target_host, self.target_port = target_host, target_port
        self.lock = threading.Lock()
        self.pairs = []
        self.blocked = False
        self.stopped = threading.Event()
        self.slots = threading.BoundedSemaphore(4)

    def start(self):
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind((self.host, self.port))
        self.port = self.listener.getsockname()[1]
        self.listener.listen(4)
        self.listener.settimeout(0.2)
        self.thread = threading.Thread(target=self.accept, daemon=True)
        self.thread.start()

    def accept(self):
        while not self.stopped.is_set():
            try:
                client, _ = self.listener.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self.lock:
                blocked = self.blocked
            if blocked or not self.slots.acquire(blocking=False):
                client.close()
                continue
            threading.Thread(target=self.forward, args=(client,), daemon=True).start()

    def forward(self, client):
        upstream = None
        pair = None
        try:
            upstream = socket.create_connection((self.target_host, self.target_port), timeout=2)
            client.settimeout(2)
            with self.lock:
                if self.blocked or self.stopped.is_set():
                    return
                pair = (client, upstream)
                self.pairs.append(pair)
            while not self.stopped.is_set():
                ready, _, _ = select.select(pair, [], [], 0.2)
                for source in ready:
                    data = source.recv(4096)
                    if not data:
                        return
                    destination = upstream if source is client else client
                    destination.sendall(data)
        except (OSError, ValueError):
            pass
        finally:
            with self.lock:
                if pair in self.pairs:
                    self.pairs.remove(pair)
            client.close()
            if upstream:
                upstream.close()
            self.slots.release()

    def set_blocked(self, value):
        with self.lock:
            self.blocked = value
            pairs = list(self.pairs) if value else []
        for pair in pairs:
            for connection in pair:
                try:
                    connection.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
                connection.close()

    def close(self):
        self.stopped.set()
        self.set_blocked(True)
        self.listener.close()
        self.thread.join(timeout=1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=1884)
    parser.add_argument("--target-host", default="127.0.0.1")
    parser.add_argument("--target-port", type=int, default=1883)
    parser.add_argument("--outage-after", type=float, default=60)
    parser.add_argument("--outage-seconds", type=float, default=45)
    parser.add_argument("--seconds", type=float, default=180)
    args = parser.parse_args()
    proxy = TcpFaultProxy(args.bind, args.port, args.target_host, args.target_port)
    proxy.start()
    started = time.monotonic()
    try:
        while time.monotonic() - started < args.seconds:
            elapsed = time.monotonic() - started
            proxy.set_blocked(args.outage_after <= elapsed < args.outage_after + args.outage_seconds)
            time.sleep(0.1)
    finally:
        proxy.close()
