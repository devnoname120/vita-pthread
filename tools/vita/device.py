"""Drive a retail console through vitacompanion (FTP 1337, commands 1338)."""
from __future__ import annotations

import ftplib
import io
import socket
import time
import zipfile
from pathlib import Path


class Device:
    def __init__(self, host: str, ftp_port: int = 1337,
                 command_port: int = 1338) -> None:
        self.host = host
        self.ftp_port = ftp_port
        self.command_port = command_port
        self._connection: ftplib.FTP | None = None

    def command(self, text: str, timeout: float = 20.0) -> str:
        for attempt in range(5):
            try:
                return self._command(text, timeout)
            except OSError:
                if attempt == 4:
                    raise
                time.sleep(2.0)
        raise AssertionError("unreachable")

    def _command(self, text: str, timeout: float) -> str:
        with socket.create_connection((self.host, self.command_port),
                                      timeout=timeout) as connection:
            connection.sendall(text.encode() + b"\n")
            connection.settimeout(3.0)
            chunks = []
            try:
                while chunk := connection.recv(4096):
                    chunks.append(chunk)
                    if chunk.endswith(b"\n"):
                        break
            except TimeoutError:
                pass
        return b"".join(chunks).decode(errors="replace").strip()

    def _ftp(self) -> ftplib.FTP:
        """Connect, riding out resets while a title starts or crashes."""
        for attempt in range(10):
            ftp = ftplib.FTP()
            try:
                ftp.connect(self.host, self.ftp_port, timeout=15)
                ftp.login()
                return ftp
            except (OSError, EOFError, ftplib.Error):
                ftp.close()
                if attempt == 9:
                    raise
                time.sleep(1.0 + attempt)
        raise AssertionError("unreachable")

    def _session(self, operation):
        """Run an operation on the one kept connection, because polling with a
        new connection each time overloads the console.  Reconnect if the old
        connection went away."""
        for attempt in range(3):
            if self._connection is None:
                self._connection = self._ftp()
            try:
                return operation(self._connection)
            except ftplib.error_perm:
                raise
            except (OSError, EOFError, ftplib.Error):
                self._connection.close()
                self._connection = None
                if attempt == 2:
                    raise
                time.sleep(1.0)
        raise AssertionError("unreachable")

    def upload(self, files: dict[str, bytes]) -> None:
        """Write files given by absolute device path, e.g. ux0:/data/a.txt."""
        made: set[str] = set()
        for destination, content in files.items():
            parts = destination.split("/")
            for depth in range(2, len(parts)):
                directory = "/".join(parts[:depth])
                if directory in made:
                    continue
                made.add(directory)
                try:
                    self._session(lambda ftp: ftp.mkd("/" + directory))
                except ftplib.error_perm:
                    pass
            self._session(lambda ftp: ftp.storbinary(
                "STOR /" + destination, io.BytesIO(content)))

    def download(self, source: str) -> bytes | None:
        def retrieve(ftp: ftplib.FTP) -> bytes:
            buffer = io.BytesIO()
            ftp.retrbinary("RETR /" + source, buffer.write)
            return buffer.getvalue()

        try:
            return self._session(retrieve)
        except (OSError, EOFError, ftplib.Error):
            return None

    def names(self, directory: str) -> list[str]:
        def listing(ftp: ftplib.FTP) -> list[str]:
            lines: list[str] = []
            ftp.cwd("/" + directory)
            ftp.retrlines("NLST", lines.append)
            return lines

        try:
            lines = self._session(listing)
        except ftplib.error_perm:
            return []
        return [line.rstrip("/").split("/")[-1] for line in lines]

    def delete(self, *paths: str) -> None:
        for path in paths:
            try:
                self._session(lambda ftp: ftp.delete("/" + path))
            except ftplib.error_perm:
                pass

    def save_shell_dumps(self, directory: Path) -> None:
        """Copy SceShell crash dumps, which the console removes by itself.

        vitacompanion runs inside SceShell, so losing the connection usually
        means that SceShell crashed."""
        for name in self.names("ux0:/data"):
            if "SceShell" not in name or (directory / name).exists():
                continue
            if content := self.download(f"ux0:/data/{name}"):
                directory.mkdir(parents=True, exist_ok=True)
                (directory / name).write_bytes(content)
                print(f"saved {directory / name}", flush=True)

    def installed(self, title_id: str) -> bool:
        return title_id in self.names("ux0:/app")

    def install(self, vpk: Path, title_id: str) -> None:
        """Install a title once, then only replace its files."""
        with zipfile.ZipFile(vpk) as archive:
            files = {name: archive.read(name) for name in archive.namelist()
                     if not name.endswith("/")}
        self.command(f"quit {title_id}")
        if self.installed(title_id):
            self.upload({f"ux0:/app/{title_id}/{name}": content
                         for name, content in files.items()
                         if not name.startswith("sce_sys/")})
            return
        staging = f"ux0:/data/pte-hardening/staging-{title_id}"
        self.upload({f"{staging}/{name}": content
                     for name, content in files.items()})
        print(self.command(f"promote {staging}", timeout=120.0))
        for _ in range(60):
            if self.installed(title_id):
                return
            time.sleep(1.0)
        raise SystemExit(f"{title_id} was not installed")
