"""Show or set Adventure progress in a Peggle (XBLA) profile save.

Usage:
  peggle_save.py show [profile_dir]
  peggle_save.py goto STAGE LEVEL [profile_dir]

STAGE and LEVEL count from 1, as the game shows them (2-5 is Stage 2,
level 5). `goto` marks every earlier Stage as cleared and makes STAGE-LEVEL
the current and furthest level, so the Adventure offers it next. Beat it in
game and the game writes the rest itself (scores, stats, unlocks).

profile_dir defaults to ~/.local/share/repiggle/58410889/profile/User.
The game must not be running: it rewrites the save when it exits. Before
changing anything, `goto` copies both save files into a timestamped
backup-YYYYmmdd-HHMMSS folder next to them.

Layout of 63E83FFF (the game's TITLE_SPECIFIC1 profile setting), from
comparing saves before and after beating levels. All values little-endian
u32, Stage and level counting from 0:
  0x00  0x1C (header/version)
  0x04  current Stage       0x08  current level
  0x0C  last Stage cleared  (only meaningful once 0x18 > 0)
  0x10  furthest Stage      0x14  furthest level
  0x18  number of Stages cleared
  0x58  feature flags (clearing Stage 1 set 0x10: Quick Play, Master Duel)
Best scores are in 63E83FFE, big-endian u32, slot = stage * 5 + level.
"""
import os, shutil, struct, sys, time

SETTINGS = '63E83FFF'
SCORES = '63E83FFE'
SIZE = 458
STAGES, LEVELS = 11, 5  # the base Adventure: 11 Masters, 5 levels each


def default_dir():
    data = os.environ.get('XDG_DATA_HOME') or os.path.expanduser('~/.local/share')
    return os.path.join(data, 'repiggle', '58410889', 'profile', 'User')


def u32(b, off):
    return struct.unpack_from('<I', b, off)[0]


def show(b):
    cur, furthest = (u32(b, 4), u32(b, 8)), (u32(b, 0x10), u32(b, 0x14))
    print(f'current  {cur[0] + 1}-{cur[1] + 1}')
    print(f'furthest {furthest[0] + 1}-{furthest[1] + 1}')
    print(f'Stages cleared {u32(b, 0x18)}, last cleared index {u32(b, 0x0C)}')
    print(f'feature flags 0x{b[0x58]:02X}')


def main(argv):
    if len(argv) < 2 or argv[1] not in ('show', 'goto'):
        sys.exit(__doc__)
    if argv[1] == 'goto':
        if len(argv) < 4:
            sys.exit(__doc__)
        stage, level = int(argv[2]), int(argv[3])
        if not (1 <= stage <= STAGES and 1 <= level <= LEVELS):
            sys.exit(f'Stage must be 1-{STAGES} and level 1-{LEVELS}')
        folder = argv[4] if len(argv) > 4 else default_dir()
    else:
        folder = argv[2] if len(argv) > 2 else default_dir()

    path = os.path.join(folder, SETTINGS)
    b = bytearray(open(path, 'rb').read())
    if len(b) != SIZE or u32(b, 0) != 0x1C:
        sys.exit(f'{path} is not a save this tool knows (size {len(b)}, header 0x{u32(b, 0):X})')

    if argv[1] == 'show':
        show(b)
        return

    backup = os.path.join(folder, time.strftime('backup-%Y%m%d-%H%M%S'))
    os.makedirs(backup)
    for name in (SETTINGS, SCORES):
        if os.path.exists(os.path.join(folder, name)):
            shutil.copy2(os.path.join(folder, name), backup)

    s, l = stage - 1, level - 1
    for off, val in ((0x04, s), (0x08, l), (0x10, s), (0x14, l), (0x18, s)):
        struct.pack_into('<I', b, off, val)
    if s > 0:
        struct.pack_into('<I', b, 0x0C, s - 1)
    open(path, 'wb').write(b)
    print(f'backup in {backup}')
    show(b)


if __name__ == '__main__':
    main(sys.argv)
