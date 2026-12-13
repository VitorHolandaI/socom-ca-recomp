import os
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name('runner_jogo.sh')


class FakeRepo:
    """Árvore mínima com um runner e uma fonte de datas controladas."""

    def __init__(self, root: Path) -> None:
        self.root = root
        self.runner = root / 'build/pgo_atual/ps2EntryRunner_use'
        self.source = root / 'ps2xRuntime/src/lib/camera.cpp'
        for folder in ('build/pgo_atual', 'ps2xRuntime/src/lib',
                       'ps2xRuntime/include', 'ps2xIOP'):
            (root / folder).mkdir(parents=True)

    def write(self, path: Path, mtime: int) -> None:
        path.write_text('')
        path.chmod(0o755)
        os.utime(path, (mtime, mtime))

    def resolve(self) -> subprocess.CompletedProcess[str]:
        env = {k: v for k, v in os.environ.items() if k != 'RUNNER_BIN'}
        command = f'source "{SCRIPT}"; runner_do_jogo "{self.root}"'
        return subprocess.run(['bash', '-c', command], env=env, text=True,
                              capture_output=True, check=False)


class RunnerDoJogoTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.repo = FakeRepo(Path(folder.name))

    def test_missing_runner_fails_naming_the_path(self) -> None:
        result = self.repo.resolve()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(str(self.repo.runner), result.stderr)

    def test_fresh_runner_is_silent(self) -> None:
        self.repo.write(self.repo.source, 1000)
        self.repo.write(self.repo.runner, 2000)
        result = self.repo.resolve()
        self.assertEqual(result.stdout.strip(), str(self.repo.runner))
        self.assertEqual(result.stderr, '')

    def test_newer_source_warns_but_still_resolves(self) -> None:
        self.repo.write(self.repo.runner, 1000)
        self.repo.write(self.repo.source, 2000)
        result = self.repo.resolve()
        self.assertEqual(result.returncode, 0)
        self.assertIn('mais novo', result.stderr)


class VerticesNativosTest(unittest.TestCase):
    def child_value(self, choice: str | None) -> str:
        env = {k: v for k, v in os.environ.items() if k != 'PS2X_VU1_NATIVE'}
        if choice is not None:
            env['PS2X_VU1_NATIVE'] = choice
        command = (f'source "{SCRIPT}"; escolher_vertices_nativos; '
                   'printenv PS2X_VU1_NATIVE || echo ausente')
        return subprocess.run(['bash', '-c', command], env=env, text=True,
                              capture_output=True, check=True).stdout.strip()

    def test_native_path_is_on_by_default(self) -> None:
        self.assertEqual(self.child_value(None), '1')

    def test_zero_removes_the_variable_the_runtime_only_checks_for(self) -> None:
        self.assertEqual(self.child_value('0'), 'ausente')


if __name__ == '__main__':
    unittest.main()
