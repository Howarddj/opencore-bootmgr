import subprocess, sys, time, os, select, re, pyte
scr=pyte.Screen(100,31); st=pyte.ByteStream(scr)
keys = sys.argv[1:]  # sequence of tokens
cmd = ["qemu-system-x86_64","-machine","q35","-m","512","-nographic","-net","none",
 "-drive","if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd",
 "-drive","if=pflash,format=raw,file=/tmp/t/vars.fd",
 "-drive","format=raw,file=/tmp/t/disk.img"]
p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
os.set_blocking(p.stdout.fileno(), False)
buf=b""
def pump(t):
    global buf
    end=time.time()+t
    while time.time()<end:
        r,_,_=select.select([p.stdout],[],[],0.2)
        if r:
            try: d=os.read(p.stdout.fileno(),65536)
            except BlockingIOError: continue
            buf+=d; st.feed(d)
M={"UP":b"\x1b[A","DOWN":b"\x1b[B","PGUP":b"\x1b[5~","PGDN":b"\x1b[6~","DEL":b"\x1b[3~","ESC":b"\x1b","ENTER":b"\r","SPACE":b" "}
pump(float(os.environ.get("BOOTWAIT","25")))
for k in keys:
    if k.startswith("WAIT"): pump(float(k[4:])); continue
    if k.startswith("TXT:"): data=k[4:].encode()
    else: data=M.get(k,k.encode())
    p.stdin.write(data); p.stdin.flush(); pump(1.5)
    if os.environ.get("SNAP"): print("=== after",k); print("\n".join(l.rstrip() for l in scr.display if l.strip()))
pump(2)
p.kill()
print("=== FINAL"); print("\n".join("%2d|%s"%(i,l.rstrip()) for i,l in enumerate(scr.display)))
# render last screen crudely: strip escapes
txt=buf.decode("latin1")
open("/tmp/t/raw.txt","w").write(txt)
