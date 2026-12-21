"""SDK Studio's command tests (tools/studio/tests), run with the rest of the suite."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/studio/tests"))
from test_studio_commands import *  # noqa: E402,F401,F403  (each TestCase is collected here)
