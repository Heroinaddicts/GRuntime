"""Regenerate the displaced shadow receiver using the Runtime shader compiler."""
import argparse
from pathlib import Path
import sys

root = Path(__file__).resolve().parent
sys.path.insert(0, str(root.parents[1] / "Renderer" / "Shaders"))
from GenerateShaders import generate

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("shadercross", type=Path)
parser.add_argument("--output", type=Path, default=root / "GeneratedDisplacedReceiver.h")
args = parser.parse_args()
generate(args.shadercross.resolve(), root / "DisplacedReceiver.hlsl", args.output,
         [("DisplacedVertex", "vertex"), ("DisplacedFragment", "fragment"), ("DisplacedDepth", "fragment")], {})
