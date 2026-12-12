"""重复验收时，错误的构建目录和预检失败都必须撤销旧的成功结果。"""

import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
import verify_m2


class Acceptance(unittest.TestCase):
    def test_preflight_invalidates_previous_success(self):
        with tempfile.TemporaryDirectory() as temporary:
            build = Path(temporary)
            info = build / "meson-info"
            info.mkdir()
            report = build / "report.json"
            args = ["verify_m2.py", "--build-dir", str(build), "--report-dir", str(build)]
            options = [{"name": name, "value": True} for name in ("tests", "werror")]
            (info / "intro-dependencies.json").write_text("[]")
            for disabled, source in ((True, ROOT), (False, build)):
                with self.subTest(disabled=disabled, source=source):
                    report.write_text(json.dumps({"success": True, "complete_m2_validation": True}))
                    (info / "intro-buildoptions.json").write_text(json.dumps([] if disabled else options))
                    (info / "meson-info.json").write_text(json.dumps({"directories": {"source": str(source)}}))
                    with mock.patch.object(sys, "argv", args), \
                            mock.patch.object(verify_m2, "run_command", return_value=1) as run, \
                            mock.patch.object(verify_m2, "source_digest", return_value={}), \
                            contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as failure:
                        verify_m2.main()
                    self.assertEqual(failure.exception.code, 2)
                    run.assert_not_called()
                    result = json.loads(report.read_text(encoding="utf-8"))
                    self.assertIs(result["success"], False)
                    self.assertIs(result["complete_m2_validation"], False)


if __name__ == "__main__":
    unittest.main()
