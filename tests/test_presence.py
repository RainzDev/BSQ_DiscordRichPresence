import subprocess
import tempfile
import unittest
from pathlib import Path


class PresenceTests(unittest.TestCase):
    def test_activity_transitions(self):
        root = Path(__file__).resolve().parents[1]
        with tempfile.TemporaryDirectory() as temp:
            binary = Path(temp) / "presence"
            subprocess.run(
                ["c++", "-std=c++20", "-Iinclude", "-Isrc", "tests/presence.cpp", "-o", binary],
                cwd=root, check=True,
            )
            subprocess.run([binary], check=True)
