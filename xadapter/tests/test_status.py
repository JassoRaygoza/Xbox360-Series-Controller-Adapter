"""Verify the status reader against old and extended Xbox status blocks."""

import importlib.util
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
import unittest


SPEC = importlib.util.spec_from_file_location("xa", Path(__file__).resolve().parents[1] / "xbox360" / "xa.py")
xa = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(xa)


class Memory:
    def __init__(self, version, extended=True):
        self.header = (xa.STATUS_MAGIC, version, 9) + (0,) * 17
        self.extended = extended

    def u32s(self, address, count):
        words = {
            0: self.header[:count],
            xa.OFF_AUDIO: (1, 1, 100, 70, 256, 32000, 80, 0),
            xa.OFF_DIAGNOSTICS: (1, 1, 2, 3, 0, 4, 0, 64, 1, 3, 0xFFFFFF92),
            xa.OFF_AUDIO_BUFFER: (896, 128, 128),
            xa.OFF_AUDIO_PROFILES: (0, 2, 1),
        }
        result = words.get(address) if address == 0 or self.extended else None
        if result is not None:
            assert len(result) == count
        return result

    def mem(self, address, size):
        assert address == 80
        return bytes(size)


class StatusTests(unittest.TestCase):
    def test_current_status(self):
        status = xa.read_status(Memory(3), 0)
        self.assertEqual(status["audio_completed"], 64)
        self.assertEqual(status["recovery_result"], -110)
        self.assertEqual(status["pcm_pending"], 896)
        self.assertEqual(status["pcm_overrun"], 128)
        self.assertIn("1 detected, 1 ready", xa.health_lines(status)[0])
        self.assertIn("USB output failed or stalled", xa.health_lines(status)[1])

    def test_legacy_status(self):
        status = xa.read_status(Memory(1), 0)
        self.assertEqual(status["state"], 9)
        self.assertEqual(xa.health_lines(status), [])

    def test_version_two_status(self):
        status = xa.read_status(Memory(2), 0)
        self.assertEqual(status["audio_completed"], 64)
        self.assertNotIn("pcm_pending", status)

    def test_missing_extension(self):
        status = xa.read_status(Memory(2, extended=False), 0)
        self.assertEqual(status["version"], 2)
        self.assertEqual(xa.health_lines(status), [])

    def test_audio_profile_status(self):
        status = xa.read_status(Memory(4), 0)
        self.assertEqual(status["audio_active_profile"], 2)
        self.assertIn("audio profile auto, active binaural, stereo headsets 1", xa.health_lines(status))

    def test_reject_audio_profile_on_older_driver(self):
        with self.assertRaises(SystemExit):
            xa.set_audio_profile(Memory(3), [0], "binaural")

    def test_set_audio_profile_on_supported_driver(self):
        class ProfileMemory(Memory):
            command = None

            def u32s(self, address, count):
                if address == xa.OFF_AUDIO_PROFILES and count == 1:
                    return (self.command - 1,)
                return super().u32s(address, count)

            def setu32(self, address, value):
                assert address == xa.OFF_AUDIO_MODE_COMMAND
                self.command = value
                return "200- OK"

        xbox = ProfileMemory(4)
        with redirect_stdout(StringIO()):
            xa.set_audio_profile(xbox, [0x1000, 0], "binaural")
        self.assertEqual(xbox.command, 3)


if __name__ == "__main__":
    unittest.main()
