"""Add the RapidsSE client to an installed VectorDBBench (run with the python of that installation).

  python install_client.py        # copies rapidsse/ into vectordb_bench/backend/clients and registers it
"""
import os
import shutil

import vectordb_bench

root = os.path.dirname(vectordb_bench.__file__)
here = os.path.dirname(os.path.abspath(__file__))
dst = os.path.join(root, "backend", "clients", "rapidsse")
shutil.rmtree(dst, ignore_errors=True)
shutil.copytree(os.path.join(here, "rapidsse"), dst)

p = os.path.join(root, "backend", "clients", "__init__.py")
s = open(p).read()
if "RapidsSE" not in s:
    s = s.replace('    Chroma = "Chroma"\n', '    Chroma = "Chroma"\n    RapidsSE = "RapidsSE"\n', 1)
    parts = s.split("        if self == DB.Chroma:\n")
    assert len(parts) == 4, "unexpected clients/__init__.py"
    add = [
        "        if self == DB.RapidsSE:\n            from .rapidsse.rapidsse import RapidsSE\n\n            return RapidsSE\n\n",
        "        if self == DB.RapidsSE:\n            from .rapidsse.config import RapidsSEConfig\n\n            return RapidsSEConfig\n\n",
        "        if self == DB.RapidsSE:\n            from .rapidsse.config import RapidsSEIndexConfig\n\n            return RapidsSEIndexConfig\n\n",
    ]
    s = parts[0] + "".join(add[i] + "        if self == DB.Chroma:\n" + parts[i + 1] for i in range(3))
    open(p, "w").write(s)

p = os.path.join(root, "cli", "vectordbbench.py")
s = open(p).read()
if "RapidsSE" not in s:
    s = s.replace("from .cli import cli\n", "from ..backend.clients.rapidsse.cli import RapidsSE\nfrom .cli import cli\n", 1)
    s = s.replace("cli.add_command(Chroma)\n", "cli.add_command(Chroma)\ncli.add_command(RapidsSE)\n", 1)
    open(p, "w").write(s)
print("RapidsSE client installed in", root)
