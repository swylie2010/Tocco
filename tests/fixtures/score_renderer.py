"""R31 owned-process fixture: no devices/network; sleeps only in bounded test children."""
import pathlib
import subprocess
import sys
import time

mode = sys.argv[1]
output = pathlib.Path(next(arg.split('=', 1)[1] for arg in sys.argv if arg.startswith('--print-to-pdf=')))
if mode == 'proxy':
    subprocess.Popen([sys.executable, __file__, 'delayed', *sys.argv[2:]])
    sys.exit(0)
if mode == 'delayed':
    time.sleep(0.3)
if mode == 'hang':
    child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(120)'])
    markers = [arg.split('=', 1)[1] for arg in sys.argv if arg.startswith('--pid-file=')]
    if markers:
        pathlib.Path(markers[0]).write_text(str(child.pid))
    time.sleep(120)
if mode == 'nonzero':
    sys.exit(7)
if mode == 'empty':
    output.write_bytes(b'')
elif mode == 'malformed':
    output.write_bytes(b'%PDF-1.4\n/Type /Page\nstartxref\n999999\n%%EOF\n')
else:
    objects = [b'<< /Type /Catalog /Pages 2 0 R >>', b'<< /Type /Pages /Kids [3 0 R] /Count 1 >>',
               b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] >>']
    data = b'%PDF-1.4\n'; offsets = [0]
    for index, obj in enumerate(objects, 1):
        offsets.append(len(data)); data += str(index).encode() + b' 0 obj\n' + obj + b'\nendobj\n'
    start = len(data)
    data += b'xref\n0 4\n0000000000 65535 f \n'
    data += b''.join(f'{offset:010d} 00000 n \n'.encode() for offset in offsets[1:])
    data += f'trailer\n<< /Size 4 /Root 1 0 R >>\nstartxref\n{start}\n%%EOF\n'.encode()
    output.write_bytes(data)
