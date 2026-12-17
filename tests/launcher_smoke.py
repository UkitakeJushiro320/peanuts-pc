"""Boot a synthetic dropped folder through the staged Windows GUI and Vulkan."""
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    game = root / 'Drop test'
    game.mkdir()
    (game / 'title_id.txt').write_text('0100AAAA0000B000')
    nso = bytearray(0x1100)
    for index, word in {0: 0x304f534e, 4: 256, 6: 4096, 8: 0x1100, 12: 0x1100,
                        9: 4096, 13: 4096, 64: 0x14000002, 66: 0xffffffff}.items():
        struct.pack_into('<I', nso, index * 4, word)
    (game / 'main').write_bytes(nso)
    subprocess.run([sys.argv[1], '--check-launcher', game], cwd=root, check=True, timeout=35)
    data = root / 'PeanutsData'
    library = json.loads((data / 'library.json').read_bytes())
    assert library['games'][0]['id'] == '0100AAAA0000B000'
    log = next((data / 'traces').glob('trace-*.json'))
    summary = json.loads(log.read_bytes())['summary']
    assert summary['first_blocker']['opcode'] == 0xffffffff, summary
    assert summary['ipc_stubbed'] == 0, summary
