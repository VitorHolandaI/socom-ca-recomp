import tempfile
import unittest
from pathlib import Path

import rebuild_runner_units


class RewriteCompileArgsTest(unittest.TestCase):
    def test_current_headers_go_first_and_the_old_pch_is_dropped(self) -> None:
        args = ["g++", "-I/old/ps2xRuntime/include", "-I/old/build/_deps/raylib-src/src", "-Winvalid-pch",
                "-include", "/old/build/fast/CMakeFiles/ps2EntryRunner.dir/cmake_pch.hxx",
                "-o", "CMakeFiles/unity_9_cxx.cxx.o", "-c", "/old/unity_9_cxx.cxx"]
        out = rebuild_runner_units.rewrite_compile_args(args, "/new", "/tmp/plain.hxx", "/tmp/main.o")
        self.assertEqual(out, ["g++", "-I/new/ps2xRuntime/include", "-I/old/ps2xRuntime/include",
                               "-I/old/build/_deps/raylib-src/src", "-include", "/tmp/plain.hxx",
                               "-o", "/tmp/main.o", "-c", "/old/unity_9_cxx.cxx"])

    def test_other_includes_are_left_alone(self) -> None:
        args = ["g++", "-include", "config.h", "-I/old/ps2xIOP/include"]
        self.assertEqual(rebuild_runner_units.rewrite_compile_args(args, "/new", "p", "o"), args)


class FindStaleUnitiesTest(unittest.TestCase):
    def runner_with(self, tmp: str, includes: dict[str, str]) -> Path:
        unity_dir = Path(tmp) / "CMakeFiles" / "ps2EntryRunner.dir" / "Unity"
        unity_dir.mkdir(parents=True)
        for unity, source in includes.items():
            (unity_dir / unity).write_text(f'#include "/r/ps2xRuntime/src/{source}"\n')
        return Path(tmp)

    def test_returns_each_unity_holding_a_wanted_source_once(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            runner = self.runner_with(tmp, {"unity_0_cxx.cxx": "runner/FUN_a.cpp",
                                            "unity_1_cxx.cxx": "main.cpp",
                                            "unity_2_cxx.cxx": "runner/FUN_b.cpp"})
            found = rebuild_runner_units.find_stale_unities(runner, ("/main.cpp", "/FUN_b.cpp"))
            self.assertEqual([unity.name for unity in found], ["unity_1_cxx.cxx", "unity_2_cxx.cxx"])

    def test_a_missing_source_is_named(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            runner = self.runner_with(tmp, {"unity_1_cxx.cxx": "main.cpp"})
            with self.assertRaisesRegex(FileNotFoundError, "/FUN_gone.cpp"):
                rebuild_runner_units.find_stale_unities(runner, ("/main.cpp", "/FUN_gone.cpp"))


class RedirectRewrittenSourcesTest(unittest.TestCase):
    def test_the_unity_copy_includes_the_rewritten_file(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "FUN_x.cpp"
            source.write_text("original")
            unity = Path(tmp) / "unity_4_cxx.cxx"
            unity.write_text(f'#include "{source}"\n')
            out_dir = Path(tmp) / "out"
            out_dir.mkdir()
            copy = rebuild_runner_units.redirect_rewritten_sources(
                unity, out_dir, {"/FUN_x.cpp": str.upper})
            self.assertEqual(copy.read_text(), f'#include "{out_dir / "FUN_x.cpp"}"\n')
            self.assertEqual((out_dir / "FUN_x.cpp").read_text(), "ORIGINAL")
            self.assertEqual(source.read_text(), "original")

    def test_an_untouched_unity_is_compiled_as_is(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            unity = Path(tmp) / "unity_1_cxx.cxx"
            unity.write_text('#include "/r/main.cpp"\n')
            self.assertEqual(rebuild_runner_units.redirect_rewritten_sources(
                unity, Path(tmp), {"/FUN_x.cpp": str.upper}), unity)


class FindCompileEntryTest(unittest.TestCase):
    def test_a_build_folder_reached_through_a_symlink_still_matches(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            real = Path(tmp) / "main" / "build"
            real.mkdir(parents=True)
            (real / "unity_1_cxx.cxx").write_text("")
            (Path(tmp) / "worktree").mkdir()
            (Path(tmp) / "worktree" / "build").symlink_to(real)
            commands = [{"file": str(real / "other.cxx"), "command": "a"},
                        {"file": str(real / "unity_1_cxx.cxx"), "command": "b"}]
            entry = rebuild_runner_units.find_compile_entry(
                commands, Path(tmp) / "worktree" / "build" / "unity_1_cxx.cxx")
            self.assertEqual(entry["command"], "b")

    def test_a_missing_entry_names_the_file(self) -> None:
        with self.assertRaisesRegex(LookupError, "'/x/unity_9_cxx.cxx' não está no compile_commands.json"):
            rebuild_runner_units.find_compile_entry([{"file": "/x/a.cxx", "command": "a"}],
                                                   Path("/x/unity_9_cxx.cxx"))


if __name__ == "__main__":
    unittest.main()
