"""Embed the desktop subset of Peanuts Native's generated profile contract."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'dm/peanuts/profile'))
import gen_runtime_profile as native

keys = ('MEM_RESERVE', 'MEM_ALIAS', 'MEM_STACK', 'APP_POOL', 'FPS_LIMIT', 'OPMODE')
with Path(sys.argv[1]).open('w', encoding='utf-8') as output:
    for game in native.gamepy.all_games():
        values = native.parse_defines(native.gamepy.header(game))
        for modded in (False, True):
            if modded:
                values.update(native.mod_memory(game.id))
            numbers = ','.join(f'{native.as_int(values[k])}ULL' for k in keys)
            print(f'{{"{game.id}",{values["NAME"]},{int(modded)},{numbers}}},', file=output)
