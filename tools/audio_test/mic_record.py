import sys, winsound, paramiko

sec = sys.argv[1] if len(sys.argv) > 1 else "5"
c = paramiko.SSHClient()
c.set_missing_host_key_policy(paramiko.AutoAddPolicy())
c.connect("10.29.0.9", username="radxa", password="radxa")
_, out, _ = c.exec_command(f"/usr/bin/micctl rec {sec} /tmp/rec.wav")
print(out.read().decode().strip())
with c.open_sftp() as sftp:
    sftp.get("/tmp/rec.wav", "rec.wav")
    sftp.remove("/tmp/rec.wav")
c.close()
winsound.PlaySound("rec.wav", winsound.SND_FILENAME)
