"""Windows entry point. Build in WSL and package only this run's outputs."""
import os
from pathlib import Path
import runpy
import subprocess
import sys
import uuid

root = Path(__file__).resolve().parent
os.chdir(root)
proof = 'done-' + str(uuid.uuid4().int) + '-1'
marker = root / 'out' / proof
command = ['wsl.exe']
if len(sys.argv) > 1:
    command.extend(['-d', sys.argv[1]])
subprocess.run(command + ['--', 'sh', './build-cores.sh', proof], check=True)
if not marker.is_file():
    sys.exit('WSL build did not finish. Check the distribution name and BUILD.md.')
marker.unlink()
runpy.run_path(str(root / 'package-cores.py'))
