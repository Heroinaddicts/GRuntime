"""Regenerate with python -B GenerateMorphFixture.py <shadercross>."""
from pathlib import Path
import sys

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent / "Renderer" / "Shaders"))
from GenerateShaders import generate

generate(Path(sys.argv[1]), here / "RuntimeMorphFixture.hlsl", here / "GeneratedMorphFixture.h",
         [("TestVertex", "vertex"), ("TestSkin", "vertex"), ("PrecisionVertex", "vertex"),
          ("PrecisionSkin", "vertex"), ("TestColor", "fragment"), ("TestDepth", "fragment")], {})
