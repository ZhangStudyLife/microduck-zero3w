"""Only a PTY test client for commands the physical robot no longer supports."""
import os
import socket
import sys


with socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET) as client:
    client.settimeout(2)
    client.connect(os.path.join(os.environ["RUNTIME_DIRECTORY"], "control.sock"))
    client.sendall(" ".join(sys.argv[1:]).encode())
    print(client.recv(16384).decode())
