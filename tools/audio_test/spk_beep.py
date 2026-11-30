import sys, paramiko

args = " ".join(sys.argv[1:]) or "1000 2 0.4"
c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("10.29.0.9", username="radxa", password="radxa")
print(f"Zero 3W 扬声器发声: {args}")
_, out, _ = c.exec_command(f"/usr/bin/speakerctl tone {args}")
print(out.read().decode().strip())
c.close()
