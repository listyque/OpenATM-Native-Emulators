"""Generate optional AOT profiles from training directories with hits + frame.bin."""
from pathlib import Path
import subprocess
import sys

options=[]
trained="--trained" in sys.argv
if trained:
    sys.argv.remove("--trained")
if "--regions" in sys.argv:
    sys.argv.remove("--regions")
    options.append("--regions")
names=[]
for arg in sys.argv[1:]:
    name=Path(arg).stem
    assert name.isascii() and name.isidentifier() and name not in names
    paths=["--paths",arg+".train"] if trained else []
    subprocess.run([sys.executable,"-B",Path(__file__).with_name("translate.py"),
                    arg,"--snapshot",name,*options,*paths],check=True)
    names.append(name)
assert names
with Path("gen/snapshots.h").open("w") as out:
    for name in names:
        print(f'#include "{name}.h"',file=out)
    print("static const struct {const char *hash;int (*run)(W);} snapshots[]={",file=out)
    for name in names:
        print(f"    {{{name}_hash,run_{name}}},",file=out)
    print("};",file=out)
