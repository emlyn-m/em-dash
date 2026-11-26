import logging
import os
import pathlib
import re
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
from collections import Counter

TAILSCALE_BINARY = "tailscale"
# must not be a valid module name
TMPDIR = "./taildrop-inbox"
REFRESH = 0  # seconds
TIMEOUT = 10  # seconds
FETCH_TIMEOUT = 4  # keep below the kindle's SHELL_TIMEOUT
CLOSE_TIMEOUT = 5

CHUNK = 1 << 16
ACK = b"\x06"

log = logging.getLogger("uvicorn.error.taildrop")


class TaildropRouter:
    def __init__(
        self,
        binary=TAILSCALE_BINARY,
        tmp=TMPDIR,
        refresh=REFRESH,
        timeout=TIMEOUT,
        fetch_timeout=FETCH_TIMEOUT,
    ):
        self.binary = shutil.which(binary)
        self.tmp = pathlib.Path(tmp)
        self.refresh = refresh
        self.timeout = timeout
        self.fetch_timeout = fetch_timeout

        if not self.binary:
            raise ValueError(f"tailscale binary not found: {binary}")

        if self.tmp.exists() and not self.tmp.is_dir():
            raise ValueError(f"tmp dir ({self.tmp}) exists + is not a folder.")
        self.tmp.mkdir(exist_ok=True)

        self.__run = True
        self.__last_update = 0
        self.__fails: Counter[pathlib.Path] = Counter()

    def __ensure_latest(self):
        delay = time.time() - self.__last_update
        if delay < self.refresh:
            return

        fetch_start = time.time()
        batch = pathlib.Path(tempfile.mkdtemp(prefix="incoming-", dir=self.tmp))
        ready = batch.with_name(batch.name.replace("incoming-", "ready-"))
        try:
            subprocess.run(
                [self.binary, "file", "get", "--conflict=rename", "--verbose", batch],
                check=True,
                stdout=subprocess.PIPE,
                timeout=self.fetch_timeout,
            )
            batch.rename(ready)
        except (subprocess.SubprocessError, OSError) as e:
            log.error(f"taildrop fetch failed: {e}")
            self.__salvage(batch, ready, getattr(e, "stdout", None) or b"")
        for d in (batch, ready):
            if d.exists() and not any(d.iterdir()):
                d.rmdir()
        if batch.exists():
            log.warning(f"possibly incomplete files left in {batch}")
        self.__last_update = fetch_start

    def __salvage(self, batch: pathlib.Path, ready: pathlib.Path, stdout: bytes):
        for path, size in re.findall(
            rb"^wrote .* as (.+) \((\d+) bytes\)$", stdout, re.MULTILINE
        ):
            file = batch / pathlib.Path(os.fsdecode(path)).name
            if file.is_file() and file.stat().st_size == int(size):
                ready.mkdir(exist_ok=True)
                file.rename(ready / file.name)

    def __next_file(self) -> pathlib.Path | None:
        files = [f for f in self.tmp.glob("ready-*/*") if f.is_file()]
        return min(
            files, key=lambda f: (self.__fails[f], f.stat().st_mtime), default=None
        )

    def __send(self, conn: socket.socket, file: pathlib.Path):
        log.info(f"sending file {file.name}")
        with file.open("rb") as f:
            conn.sendall(struct.pack("!Q", os.fstat(f.fileno()).st_size))
            while chunk := f.read(CHUNK):
                conn.sendall(chunk)
        if conn.recv(1) != ACK:
            raise ConnectionError(f"no ack for {file.name}")

    def __handle(self, conn: socket.socket):
        self.__ensure_latest()
        file = self.__next_file()
        if not file:
            log.warning("no files to send, skipping")
            conn.sendall(struct.pack("!Q", 0))
            return

        try:
            self.__send(conn, file)
        except Exception:
            self.__fails[file] += 1
            raise
        file.unlink()
        del self.__fails[file]
        if not any(file.parent.iterdir()):
            file.parent.rmdir()

    def __recv_loop(self):
        while self.__run:
            try:
                conn, (ip, port) = self.__sock.accept()
            except TimeoutError:
                continue
            except OSError:
                if self.__run:
                    log.exception("accept failed")
                    time.sleep(1)
                continue

            with conn:
                try:
                    log.info(f"rx conn from {ip}:{port}")
                    conn.settimeout(self.timeout)
                    self.__handle(conn)
                except Exception:
                    log.exception("error inside conn handler")

    def bind(self, port: int, host="0.0.0.0"):
        self.__sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.__sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)

        self.__sock.bind((host, port))
        self.__sock.listen(1)
        self.__sock.settimeout(1.0)
        log.info(f"listen {host}:{port}")

        self.__recv_thread = threading.Thread(
            target=self.__recv_loop, args=(), daemon=True
        )
        self.__recv_thread.start()

        return self

    def join(self, timeout: float | None = None):
        self.__recv_thread.join(timeout)

    def close(self):
        self.__run = False
        self.__recv_thread.join(CLOSE_TIMEOUT)
        self.__sock.close()


if __name__ == "__main__":
    TaildropRouter().bind(4444).join()
