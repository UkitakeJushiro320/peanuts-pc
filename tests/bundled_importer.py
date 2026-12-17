"""Exercise staged x64 binaries with the importer's synthetic encrypted fixtures."""
import ctypes
import os
from pathlib import Path
import subprocess
import sys
import tempfile

stage = Path(sys.argv[1])
sys.path.insert(0, str(stage))
import _nxyaz0

assert _nxyaz0.decode(b'Yaz0' + (1).to_bytes(4, 'big') + bytes(8) + b'\x80A') == b'A'
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    subprocess.run([sys.argv[2], '--export-fixture', tmp], check=True)
    keys = root / 'prod.keys'
    base = root / 'plain-base.nsp'
    result = subprocess.check_output([stage / 'nximport_cli.exe', '--keys', keys, 'probe', base])
    assert b'0100aaaa0000b000' in result.lower(), result
    lib = ctypes.CDLL(str(stage / 'libnximport.dll'))
    assert lib.nximport_keys(os.fsencode(keys)) == 0
    lib.nximport_romfs_open.restype = ctypes.c_void_p
    handle = lib.nximport_romfs_open(b'nsp:' + os.fsencode(base))
    assert handle
    lib.nximport_romfs_close(ctypes.c_void_p(handle))
