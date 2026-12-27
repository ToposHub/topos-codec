#!/usr/bin/env python3
"""Stage this standalone SDK as a source tree, optionally with a native library."""
from __future__ import annotations

import argparse
import shutil
import sys
from pathlib import Path

CODEC_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = CODEC_DIR.parent
DEFAULT_DEST = CODEC_DIR / "dist" / "opensource" / "topos-codec"

LIB_NAMES = (
    "topos_codec.dylib", "libtopos_codec.dylib",
    "topos_codec.so", "libtopos_codec.so",
    "topos_codec.dll",
)


def copy_sources(dest: Path) -> None:
    # Keep the public repository's branding, layout, docs and relative imports.
    ignored = shutil.ignore_patterns(
        ".DS_Store", "__pycache__", "*.pyc", ".cache", ".pytest_cache",
        "build", "dist", "spikes", "*.egg-info", ".venv", "venv",
        ".git", ".env", "*.dylib", "*.so", "*.so.*", "*.dll", "*.exe", "*.o", "*.obj",
    )
    def excluded(directory: str, names: list[str]) -> set[str]:
        omitted = ignored(directory, names)
        # Historical build logs and benchmark host paths stay in the checkout.
        if Path(directory) in (CODEC_DIR / "docs", REPO_ROOT / "docs"):
            omitted.update(("windows", "intra_phase2_results.json"))
        return omitted

    for name in ("native", "docs", ".github/workflows", "python/tests"):
        shutil.copytree(REPO_ROOT / name, dest / name, ignore=excluded, dirs_exist_ok=True)
    for name in ("LICENSE", "NOTICE", "README.md", "README.zh-CN.md", "pyproject.toml", ".gitignore"):
        shutil.copy2(REPO_ROOT / name, dest / name)
    for file in REPO_ROOT.glob("Topos_*.md"):
        shutil.copy2(file, dest / file.name)
    package = dest / "python" / "topos_codec"
    (package / "lib").mkdir(parents=True, exist_ok=True)
    (package / "lib" / ".gitkeep").touch()
    for src in (REPO_ROOT / "python" / "topos_codec").glob("*.py"):
        shutil.copy2(src, package / src.name)


def find_library(library: Path | None) -> Path | None:
    if library is not None:
        return library.resolve() if library.is_file() else None
    for root in (REPO_ROOT, CODEC_DIR):
        for cfg in ("release", "debug", ""):
            directory = root / "build" / cfg
            for path in (directory, directory / "Release", directory / "Debug"):
                for name in LIB_NAMES:
                    src = path / name
                    if src.is_file():
                        return src.resolve()
    return None


def include_lib(dest: Path, library: Path) -> str:
    if library.name in LIB_NAMES:
        name = library.name
    elif library.name.endswith(".dylib"):
        name = "topos_codec.dylib"
    elif ".so." in library.name:
        name = "topos_codec.so"
    else:
        raise ValueError(f"不支持的动态库文件名: {library.name}")
    target = dest / "python" / "topos_codec" / "lib" / name
    shutil.copy2(library, target)
    return str(target.relative_to(dest))


def mark_platform_wheel(dest: Path) -> None:
    """随 wheel 打包动态库时，禁止生成错误的 py3-none-any 标记。"""
    (dest / "setup.py").write_text(
        "from setuptools import setup\n"
        "from wheel.bdist_wheel import bdist_wheel\n\n"
        "class PlatformWheel(bdist_wheel):\n"
        "    def finalize_options(self):\n"
        "        super().finalize_options()\n"
        "        self.root_is_pure = False\n\n"
        "    def get_tag(self):\n"
        "        _, _, platform = super().get_tag()\n"
        "        return 'py3', 'none', platform\n\n"
        "setup(cmdclass={'bdist_wheel': PlatformWheel})\n",
        encoding="utf-8",
    )


def verify(dest: Path) -> None:
    for folder in ("python/topos_codec", "python/tests", "native/examples"):
        for py in (dest / folder).glob("*.py"):
            code = py.read_text(encoding="utf-8")
            compile(code, str(py), "exec")
            if "src.shared" in code:
                raise ValueError(f"Unexpected application dependency in {py}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, default=DEFAULT_DEST)
    parser.add_argument("--include-lib", action="store_true",
                        help="把已构建的动态库复制进 python/topos_codec/lib/（自包含分发）")
    parser.add_argument("--lib", type=Path,
                        help="与 --include-lib 配合，指定要打包的动态库")
    parser.add_argument("--keep", action="store_true", help="不清理已存在的输出目录")
    args = parser.parse_args()
    if args.lib is not None and not args.include_lib:
        parser.error("--lib 必须与 --include-lib 一起使用")
    library = find_library(args.lib) if args.include_lib else None
    if args.include_lib and library is None:
        print("--include-lib 要求指定现存 --lib，或先构建 release/debug 动态库",
              file=sys.stderr)
        return 1
    dest = args.dest.resolve()

    if dest == REPO_ROOT or dest in REPO_ROOT.parents or (
        dest.is_relative_to(REPO_ROOT) and not dest.is_relative_to(CODEC_DIR / "dist")
        and not dest.is_relative_to(REPO_ROOT / "dist")
        and not dest.is_relative_to(REPO_ROOT / "build")
    ):
        parser.error("Use a separate directory outside the source tree or under dist/ or build/")
    if (dest / ".git").exists():
        parser.error("Refusing to overwrite a Git checkout")
    if dest.exists() and not args.keep and any(dest.iterdir()):
        if not (dest / "python/topos_codec/__init__.py").is_file():
            parser.error("Refusing to replace an unrelated directory or Git checkout")
        shutil.rmtree(dest)
    dest.mkdir(parents=True, exist_ok=True)
    copy_sources(dest)
    lib_info = include_lib(dest, library) if library is not None else None
    if lib_info is not None:
        mark_platform_wheel(dest)
    verify(dest)

    print(f"Source package: {dest} (native library: {lib_info or 'external'})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
