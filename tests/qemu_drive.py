"""Smoke-test driver: boots a disk image in QEMU + OVMF and types keys over the serial console.

Setup (Debian/Ubuntu names; run from any scratch dir):
  apt install qemu-system-x86 ovmf mtools dosfstools && pip install pyte
  export BMDIR=$PWD
  dd if=/dev/zero of=$BMDIR/disk.img bs=1M count=64 && mkfs.vfat -F32 $BMDIR/disk.img
  mmd -i $BMDIR/disk.img ::/EFI ::/EFI/BOOT ::/EFI/OC
  mcopy -i $BMDIR/disk.img BootMgr.efi ::/EFI/BOOT/BOOTX64.EFI
  mcopy -i $BMDIR/disk.img BootMgr.efi ::/EFI/OC/OpenCore.efi   # something for the scanner to find
  cp /usr/share/OVMF/OVMF_VARS_4M.fd $BMDIR/vars.fd

Usage:  SNAP=1 python3 qemu_drive.py TXT:a ENTER DOWN ENTER ...
  tokens: UP DOWN PGUP PGDN DEL ESC ENTER SPACE, TXT:<text>, WAIT<seconds>
  env: BMDIR (default /tmp/t), BOOTWAIT (seconds to wait for boot, default 25), SNAP=1 prints a screen after each key.
The OVMF console is 100x31 here; adjust pyte.Screen below if yours differs.
"""
import subprocess, sys, time, os, select, re, pyte
scr=pyte.Screen(100,31); st=pyte.ByteStream(scr)
BMDIR = os.environ.get("BMDIR", "/tmp/t")
keys = sys.argv[1:]  # sequence of tokens
cmd = ["qemu-system-x86_64","-machine","q35","-m","512","-nographic","-net","none",
 "-drive","if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd",
 "-drive","if=pflash,format=raw,file="+BMDIR+"/vars.fd",
 "-drive","format=raw,file="+BMDIR+"/disk.img"]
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
open(BMDIR+"/raw.txt","w").write(txt)
