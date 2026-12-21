"""Regenerate the Runtime depth regression fixture using SDL_shadercross."""
import argparse
from pathlib import Path
import sys

root = Path(__file__).resolve().parent
sys.path.insert(0, str(root.parents[1] / "Renderer" / "Shaders"))
from GenerateShaders import generate

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("shadercross", type=Path)
args = parser.parse_args()
compiler = args.shadercross.resolve()
source = root / "DepthLayers.hlsl"
generate(compiler, source, root / "GeneratedDepthLayers.h",
         [("LayerVertex", "vertex"), ("LayerFragment", "fragment")], {})
