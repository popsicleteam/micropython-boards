#!/usr/bin/env python3
"""
编译 MicroPython 固件命令。

使用：
    ./build.py --port esp32 --board ESP32_GENERIC_S3 --modules lvgl,/home/you/extmod
    ./build.py espressif/s3 --modules lvgl,/home/you/extmod
    ./build.py espressif/esp32-s3-eye
"""

import argparse
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import zipfile
from datetime import datetime
from pathlib import Path

import yaml

REPO = Path(__file__).resolve().parent
BUILD_DIR = REPO / "build"
BOARDS_DIR = REPO / "boards"
MODULES_DIR = REPO / "modules"
RELEASE_DIR = REPO / "release"
MICROPY_DIR = REPO / "micropython"
PORT_DIR = MICROPY_DIR / "ports"
JOBS = str(os.cpu_count() or 4)
# --clean 时暂存/还原 IDF 已下载组件的目录（相对 ports/<port>）
IDF_DEP_DIRS = ("managed_components", "lockfiles")
COMPONENT_CACHE_DIR = BUILD_DIR / ".components"

# 复制源码时保留的顶层目录（docs/tests/ports 等不复制）
SOURCE_NAME = "micropython"
COPY_DIRS = ("py", "extmod", "lib", "drivers", "shared", "tools", "mpy-cross")
# 编译需要的子模块，按 port 区分（是该 port 的并集，含板卡可选依赖）
# 新增 port 时在这里补路径，未列出的 port 只初始化 DEFAULT_SUBMODULES
SUBMODULES = {
    "esp32": ("lib/micropython-lib", "lib/berkeley-db-1.xx"),
    "rp2": (
        "lib/micropython-lib",
        "lib/pico-sdk",
        "lib/mbedtls",
        "lib/tinyusb",
        "lib/btstack",
        "lib/mynewt-nimble",
        "lib/cyw43-driver",
        "lib/wiznet5k",
        "lib/lwip",
    ),
    "stm32": (
        "lib/micropython-lib",
        "lib/CMSIS_6",
        "lib/libhydrogen",
        "lib/stm32lib",
        "lib/tinyusb",
        "lib/mbedtls",
        "lib/lwip",
    ),
    "nrf": ("lib/micropython-lib", "lib/CMSIS_6", "lib/nrfx", "lib/tinyusb"),
    "samd": ("lib/micropython-lib", "lib/CMSIS_6", "lib/asf4", "lib/tinyusb"),
    "qemu": ("lib/micropython-lib", "lib/berkeley-db-1.xx"),
}
DEFAULT_SUBMODULES = ("lib/micropython-lib",)

BASH = "bash"


def say(msg=""):
    print(msg, flush=True)


def run(cmd, **kw):
    return subprocess.run(cmd, check=True, encoding="utf-8", **kw)


def link(dest, target):
    dest.parent.mkdir(parents=True, exist_ok=True)
    os.symlink(os.path.relpath(target, dest.parent), dest)
    say(f"linked {dest.relative_to(REPO)} -> {target}")


def is_git_repo(path):
    # 不能用 git rev-parse：它会向上找到父级仓库，把普通子目录误判为仓库
    return (path / ".git").exists() or (path / ".git").is_symlink()


def has_content(path):
    return path.is_dir() and any(path.iterdir())


def git_version_env():
    # 源码副本里没有 .git，git 会向上找到本仓库，导致固件版本号变成外层仓库的哈希
    if not is_git_repo(MICROPY_DIR):
        return {}
    env = {}
    for key, args in (
        (
            "MICROPY_GIT_TAG",
            ("describe", "--dirty", "--always", "--match", "v[1-9].*", "--abbrev=10"),
        ),
        ("MICROPY_GIT_HASH", ("rev-parse", "--short", "HEAD")),
    ):
        result = subprocess.run(
            ["git", "-C", str(MICROPY_DIR), *args],
            check=False,
            encoding="utf-8",
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
        value = result.stdout.strip()
        if result.returncode != 0 or not value:
            continue
        if key == "MICROPY_GIT_TAG" and "-" in value:
            # 与 py/makeversionhdr.py 的转换保持一致
            base, _, rest = value.partition("-")
            value = f"{base}-{rest.replace('-', '.')}"
        env[key] = value
    return env


def copy_source(src, dest, port):
    say(f"copying micropython source into {dest.relative_to(REPO)}")
    dest.mkdir(parents=True, exist_ok=True)
    for name in COPY_DIRS:
        entry = src / name
        if entry.is_dir():
            shutil.copytree(
                entry,
                dest / name,
                symlinks=True,
                dirs_exist_ok=True,
                ignore=shutil.ignore_patterns(".git"),
            )
    # 顶层文件（LICENSE、README.md 等）
    for entry in src.iterdir():
        if entry.is_file():
            shutil.copy2(entry, dest / entry.name)
    port_dir = src / "ports" / port
    if port_dir.exists():
        shutil.copytree(
            port_dir,
            dest / "ports" / port,
            symlinks=True,
            dirs_exist_ok=True,
            ignore=shutil.ignore_patterns(".git", "build-*"),
        )


def port_submodules(port):
    # 该 port 编译需要的子模块。
    return SUBMODULES.get(port, DEFAULT_SUBMODULES)


def sync_submodules(dest, port):
    # 旧副本里缺的子模块，从原始仓库补齐
    for path in port_submodules(port):
        source = MICROPY_DIR / path
        target = dest / path
        if has_content(source) and not has_content(target):
            shutil.copytree(
                source,
                target,
                symlinks=True,
                dirs_exist_ok=True,
                ignore=shutil.ignore_patterns(".git"),
            )


def update_submodules(port):
    # 确保原始 micropython 里用到的子模块已初始化，复制出来才完整。
    if not is_git_repo(MICROPY_DIR):
        return
    paths = port_submodules(port)
    missing = [path for path in paths if not has_content(MICROPY_DIR / path)]
    if not missing:
        return
    say(f"updating micropython submodules: {', '.join(missing)}")
    cmd = ["git", "-C", str(MICROPY_DIR), "submodule", "update", "--init"]
    try:
        # 与 py/mkrules.mk 一致：优先 blobless 克隆，git 版本过低时回退
        run(cmd + ["--filter=blob:none", *missing], stderr=subprocess.DEVNULL)
    except subprocess.CalledProcessError:
        run(cmd + missing)


def prepare_source(port, board):
    # 把 micropython 源码复制到 build 目录，存在则复用，返回源码路径。
    dest = BUILD_DIR / port / board / SOURCE_NAME
    if dest.exists():
        sync_submodules(dest, port)
        return dest

    tmp = dest.with_name(dest.name + ".tmp")
    shutil.rmtree(tmp, ignore_errors=True)
    copy_source(MICROPY_DIR, tmp, port)
    tmp.rename(dest)
    return dest


def stash_idf_deps(port, board):
    # 把已解析的 IDF 组件和 lock 暂存，clean 后还原，避免重新联网求解依赖。
    port_path = BUILD_DIR / port / board / SOURCE_NAME / "ports" / port
    stash_path = COMPONENT_CACHE_DIR / port / board
    shutil.rmtree(stash_path, ignore_errors=True)
    kept = False
    for name in IDF_DEP_DIRS:
        entry = port_path / name
        if entry.exists():
            stash_path.mkdir(parents=True, exist_ok=True)
            shutil.move(str(entry), str(stash_path / name))
            kept = True
    if not kept:
        shutil.rmtree(stash_path, ignore_errors=True)
        return None
    return stash_path


def restore_idf_deps(stash_path, port, board):
    if stash_path is None:
        return
    port_path = BUILD_DIR / port / board / SOURCE_NAME / "ports" / port
    for name in IDF_DEP_DIRS:
        entry = stash_path / name
        if entry.exists():
            shutil.copytree(entry, port_path / name, symlinks=True, dirs_exist_ok=True)
    shutil.rmtree(stash_path, ignore_errors=True)


def clone_dep(name, dest):
    url, tag = read_dep(name)
    say(f"cloning {name} {tag}")
    run(
        [
            "git",
            "-c",
            "advice.detachedHead=false",
            "clone",
            "-q",
            "--depth",
            "1",
            "--branch",
            tag,
            url,
            str(dest),
        ],
    )


def clone_mod(url, ref, dest, recursive=False):
    say(f"cloning {url} at {ref} into {dest.relative_to(REPO)}")
    run(["git", "init", "-q", str(dest)])
    # Git for Windows defaults core.autocrlf=true: patches checked out CRLF don't apply.
    run(["git", "-C", str(dest), "config", "core.autocrlf", "false"])
    run(["git", "-C", str(dest), "remote", "add", "origin", url])
    # A tag is fetched as a tag, so the checkout can still say which one it is.
    spec = (
        ref
        if re.fullmatch(r"[0-9a-f]{40}", ref)
        else f"refs/tags/{ref}:refs/tags/{ref}"
    )
    run(["git", "-C", str(dest), "fetch", "-q", "--depth", "1", "origin", spec])
    run(
        [
            "git",
            "-C",
            str(dest),
            "-c",
            "advice.detachedHead=false",
            "checkout",
            "-q",
            ref if spec != ref else "FETCH_HEAD",
        ]
    )
    if recursive:
        run(
            [
                "git",
                "-C",
                str(dest),
                "submodule",
                "update",
                "--init",
                "--recursive",
                "--depth",
                "1",
                "-q",
            ]
        )


def read_mods():
    rows = []
    for line in (REPO / "modules.lock").read_text().splitlines():
        line = line.partition("#")[0].strip()
        if line:
            rows.append(line.split())
    return rows


def read_dep(check_name):
    for line in (REPO / "deps.lock").read_text().splitlines():
        line = line.partition("#")[0].strip()
        if line:
            name, url, tag = line.split()
            if name == check_name:
                return url, tag
    return []


def read_config(path):
    if path.exists():
        with open(path) as f:
            return yaml.safe_load(f)


def ensure_micropython(env_path):
    if MICROPY_DIR.exists() or MICROPY_DIR.is_symlink():
        return
    if env_path:
        link(MICROPY_DIR, env_path)
    else:
        clone_dep("micropython", MICROPY_DIR)


def ensure_espidf(env_path):
    idf_path = REPO / "tools" / "esp-idf"
    if idf_path.exists() or idf_path.is_symlink():
        return idf_path
    if env_path:
        link(idf_path, env_path)
    else:
        clone_dep("esp-idf", idf_path)
        # 安装环境
        run(f"{idf_path / 'install.sh'}")
    return idf_path


def ensure_idf_deps(board_config, port_path):
    main_deps_yml = port_path / "main" / "idf_component.yml"
    main_deps = read_config(main_deps_yml)
    if board_config.get("modules") is not None:
        for mod in board_config["modules"]:
            mod_path = Path(mod)
            idf_deps = read_config(MODULES_DIR / mod_path / "idf_component.yml")
            if idf_deps is None:
                idf_deps = read_config(BOARDS_DIR / mod_path / "idf_component.yml")
            if idf_deps is not None and main_deps is not None:
                for dep, ver in idf_deps["dependencies"].items():
                    main_deps["dependencies"][dep] = ver
                with open(main_deps_yml, "w", encoding="utf-8") as f:
                    yaml.dump(main_deps, f, allow_unicode=True)


def ensure_sdkconfig(board_config, port_path):
    sdkconfig = []
    board_path = port_path / "boards" / board_config["board"]

    partition_csv = board_path / "partitions.csv"
    if partition_csv.exists():
        flash = "4MB" if board_config.get("flash") is None else board_config["flash"]
        rel_partition_path = partition_csv.relative_to(port_path)
        sdkconfig += [
            f'CONFIG_ESPTOOLPY_FLASHSIZE="{flash}"',
            f"CONFIG_ESPTOOLPY_FLASHSIZE_{flash}=y",
            "CONFIG_PARTITION_TABLE_CUSTOM=y",
            f'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="{rel_partition_path}"',
            f'CONFIG_PARTITION_TABLE_FILENAME="{rel_partition_path}"',
        ]

    if board_config.get("sdkconfig") is not None:
        for key, val in board_config["sdkconfig"].items():
            if type(val) is str and val != "y":
                val = f'"{val}"'
            elif type(val) is bool:
                val = "y" if val else ""
            sdkconfig.append(f"CONFIG_{key}={val}")

    if len(sdkconfig) > 0:
        sdkconfig_path = board_path / "sdkconfig.board"
        existing = (
            sdkconfig_path.read_text(encoding="utf-8").splitlines()
            if sdkconfig_path.exists()
            else []
        )
        with open(sdkconfig_path, "a", encoding="utf-8") as f:
            for line in sdkconfig:
                writeline(f, line, existing)


def writeline(f, line, search):
    if line not in search:
        f.write(f"{line}\n")


def set_cmake_option(path, name, value):
    # 写入 mpconfigboard.cmake 里的 set(<name> ...)，重复编译时不会累积重复行。
    lines = path.read_text(encoding="utf-8").splitlines() if path.exists() else []
    lines = [line for line in lines if not line.startswith(f"set({name} ")]
    lines.append(f'set({name} "{value}")')
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def ensure_lvgl_fonts(board_config, mpconfigboard_cmake):
    # lvgl 字体选择：
    #   lvgl_fonts:
    #     - font_puhui_14
    #     - font_puhui_16
    #   lvgl_font_default: font_puhui_14   # 可选，缺省为列表第一个
    fonts = board_config.get("lvgl_fonts")
    if fonts is None:
        return
    if isinstance(fonts, str):
        fonts = [fonts]

    fonts_dir = MODULES_DIR / "lvgl" / "fonts"
    available = sorted(p.stem for p in fonts_dir.glob("*.c"))
    unknown = [font for font in fonts if font not in available]
    if not fonts or unknown:
        names = ", ".join(unknown) if unknown else "（空列表）"
        say(f"lvgl_fonts 配置有误: {names}")
        say(f"可选字体: {', '.join(available)}")
        raise SystemExit(1)

    default = board_config.get("lvgl_font_default") or fonts[0]
    if default not in fonts:
        say(f"lvgl_font_default {default} 不在 lvgl_fonts 中")
        raise SystemExit(1)

    set_cmake_option(mpconfigboard_cmake, "LVGL_FONTS", ";".join(fonts))
    set_cmake_option(mpconfigboard_cmake, "LVGL_FONT_DEFAULT", default)


def ensure_i18n(arg_board, board_path):
    board_dir = BOARDS_DIR / Path(arg_board)
    if not (board_dir / "i18n").is_dir():
        return
    say(f"generating i18n for {arg_board}")
    run(
        [
            sys.executable,
            str(REPO / "tools" / "gen_i18n.py"),
            arg_board,
            "--out",
            str(board_path),
        ]
    )


def ensure_modules(board_config, port_path):
    board_path = port_path / "boards" / board_config["board"]

    manifest_py = board_path / "manifest.py"
    with open(manifest_py, "a", encoding="utf-8") as f:
        manifest = manifest_py.read_text().splitlines() if manifest_py.exists() else []

        writeline(f, 'include("$(PORT_DIR)/boards")', manifest)  # 默认模块

        # 模块
        if board_config.get("modules") is not None:
            ext_modules = ({item[0]: item for item in read_mods()}).items()
            for mod in board_config["modules"]:
                # 初始模块
                for ext_mod_key, ext_mod in ext_modules:
                    if mod == ext_mod_key.partition("/")[0]:
                        mod_dir, url, ref = ext_mod
                        mod_path = MODULES_DIR / Path(mod_dir)
                        if not (mod_path.exists() or mod_path.is_symlink()):
                            clone_mod(url, ref, mod_path, False)

                mod_path = Path(mod)
                if (MODULES_DIR / mod_path).exists():  # ex. lvgl
                    writeline(
                        f,
                        f'include("{(MODULES_DIR / mod_path).as_posix()}")',
                        manifest,
                    )
                elif (BOARDS_DIR / mod_path).exists():  # ex. boards/extmod
                    writeline(
                        f,
                        f'include("{(BOARDS_DIR / mod_path).as_posix()}")',
                        manifest,
                    )
                elif mod_path.exists():  # ex. /path/you/extmod
                    writeline(f, f'include("{mod_path.resolve()}")', manifest)
                else:  # ex. aioble
                    writeline(f, f'require("{mod}")', manifest)

        # 设备驱动
        if board_config.get("devices") is not None:
            for drv in board_config["devices"]:
                drv_path = Path(drv)
                if (MODULES_DIR / "devices" / drv_path).exists():
                    writeline(
                        f,
                        f'include("{(MODULES_DIR / "devices" / drv_path).as_posix()}")',
                        manifest,
                    )

        # 补充公共模块
        for mod in ("base64", "hmac", "logging", "threading"):
            writeline(f, f'require("{mod}")', manifest)

        # 自定义模块
        if (board_path / "modules").exists():
            writeline(f, 'freeze("modules")', manifest)
        else:
            for mod in (
                "board_config.py",
                "boot.py",
                "main.py",
                "example.py",
                "i18n.py",
            ):
                if (board_path / mod).exists():
                    writeline(f, f'module("{mod}")', manifest)


def ensure_board(board_config, arg_board, port_path):
    base_path = port_path / "boards" / board_config["base"]
    board_path = port_path / "boards" / board_config["board"]
    if base_path.exists():
        shutil.copytree(
            str(base_path),
            str(board_path),
            dirs_exist_ok=True,
        )
    shutil.copytree(
        str(BOARDS_DIR / Path(arg_board)),
        str(board_path),
        ignore=shutil.ignore_patterns(
            "mpconfig.yml", "romfs", "*.romfs", "*_data", "*.md"
        ),
        dirs_exist_ok=True,
    )


def make_mpy_cross(source_dir):
    dest = source_dir / "mpy-cross" / "build" / "mpy-cross"
    if not dest.exists():
        run(
            ["make", "-C", str(source_dir / "mpy-cross"), "-j", JOBS],
            stdout=subprocess.DEVNULL,
        )


def make_board(prefix, board_config, port_path):
    port = board_config["port"]
    board = board_config["board"]
    variant = board_config.get("variant")
    build_path = BUILD_DIR / port / board

    make = [
        "make",
        "-C",
        str(port_path),
        f"BUILD={build_path}",
    ]
    if board:
        make.append(f"BOARD={board}")
        if variant:
            make.append(f"BOARD_VARIANT={variant}")

    env = {**os.environ, **git_version_env()}
    # idf-component-manager 默认每次 configure 都检查组件新版本（会重新求解依赖），
    # 每次都要对 git 依赖（micropython/tinyusb-espressif）执行 git fetch，网络差时构建失败。
    env.setdefault("IDF_COMPONENT_CHECK_NEW_VERSION", "0")

    try:
        run([BASH, "-c", prefix + shlex.join(make)], env=env)
    except subprocess.CalledProcessError:
        return

    for name in ("firmware.bin", "firmware.uf2", "micropython"):
        firmware_path = build_path / name
        if firmware_path.exists():
            return firmware_path


def read_partitions(board_path):
    # 读取 partitions.csv，返回 {分区名: 偏移地址}。
    partition_csv = board_path / "partitions.csv"
    partitions = {}
    if not partition_csv.exists():
        return partitions
    for line in partition_csv.read_text(encoding="utf-8").splitlines():
        line = line.partition("#")[0].strip()
        if not line:
            continue
        parts = [p.strip() for p in line.split(",")]
        if len(parts) >= 4 and parts[3]:
            partitions[parts[0]] = parts[3]
    return partitions


def esptool_merge(flasher_args, extra_files, output_path):
    # 生成 esptool merge_bin 命令，extra_files 为 (分区偏移, 文件) 列表。
    cmd = ["esptool.py"]
    cmd.extend(["--chip", flasher_args.get("extra_esptool_args", {}).get("chip", "")])
    cmd.extend(["merge_bin", "-o", str(output_path)])
    cmd.extend(flasher_args.get("write_flash_args", []))

    base_path = output_path.parent
    entries = {}
    for addr_str, file_path in flasher_args.get("flash_files", {}).items():
        entries[int(addr_str, 16)] = str(base_path / Path(file_path))
    for addr_str, file_path in extra_files:
        entries[int(addr_str, 16)] = str(file_path)
    for addr_int in sorted(entries):
        cmd.extend([hex(addr_int), entries[addr_int]])
    return cmd


def partition_data_files(board_dir, partitions, romfs_path):
    # 以分区名命名的板级目录：(分区偏移, 目录里的文件)。
    extra_files = []
    for path in sorted(board_dir.iterdir()):
        if not path.is_dir() or path == romfs_path:
            continue
        offset = partitions.get(path.name)
        if offset is None:
            continue
        files = [p for p in path.iterdir() if p.is_file() and p.name != ".DS_Store"]
        if len(files) > 1:
            say(f"error: {path.relative_to(board_dir)} 里只能放一个文件")
            raise SystemExit(1)
        if files:
            extra_files.append((offset, files[0]))
    return extra_files


def make_merged_firmware(prefix, board_dir, firmware_path):
    # 把 romfs 和分区 raw data 合并进 firmware，返回 merged 文件路径。
    build_path = firmware_path.parent

    flasher_args_json = build_path / "flasher_args.json"
    if not flasher_args_json.exists():
        return

    partitions = read_partitions(board_dir)
    if not partitions:
        return

    cmds = []
    extra_files = []

    # romfs 需要先编译成镜像
    romfs_path = board_dir / "romfs"
    if romfs_path.is_dir() and "romfs" in partitions:
        romfs_img = build_path / "romfs.img"
        cmds.append(
            ["mpremote", "romfs", "-o", str(romfs_img), "build", str(romfs_path)]
        )
        extra_files.append((partitions["romfs"], romfs_img))

    # 其余以分区名命名的目录，直接按原始数据合并
    extra_files += partition_data_files(board_dir, partitions, romfs_path)
    if not extra_files:
        return

    output_path = build_path / f"merged_{firmware_path.name}"
    with flasher_args_json.open(encoding="utf-8") as f:
        data = json.load(f)
        cmds.append(esptool_merge(data, extra_files, output_path))

    try:
        cmds = [shlex.join(c) for c in cmds]
        run([BASH, "-c", prefix + " && ".join(cmds)])
    except subprocess.CalledProcessError:
        return
    return output_path


def build(args):
    # 检查编译环境
    ensure_micropython(os.environ.get("MICROPY_DIR"))

    # 读取开发板配置
    mpconfig_path = BOARDS_DIR / Path(args.board) / "mpconfig.yml"
    custom_board = mpconfig_path.exists()
    if not custom_board:
        # micropython 原有开发板
        port, board = args.board.split("/")
        if not (PORT_DIR / port / "boards" / board).exists():
            say(f"not found {port}/{board}")
            return
        board_config = {}
        board_config["port"] = port
        board_config["board"] = board
        board_config["variant"] = args.variant
        board_config["modules"] = args.modules
    else:
        # 自定义开发板
        board_config = read_config(mpconfig_path)
        if board_config is None:
            say(f"read {args.board}/mpconfig.yml failed.")
            return
        port = board_config["port"]
        board = re.sub(r"[^A-Za-z0-9]+", "_", args.board)
        board_config["board"] = board
        if args.modules is not None:
            modules = []
            if board_config.get("modules") is not None:
                modules += board_config["modules"]
            modules += args.modules.split(",")
            board_config["modules"] = modules

    # 复制源码到 build 目录，编译过程中的修改不会影响原始 micropython
    # 子模块缺失时先初始化，保证复制出来的源码完整
    update_submodules(port)
    build_path = BUILD_DIR / port / board
    stash_path = None
    if args.clean:
        say(f"cleaning {build_path.relative_to(REPO)}")
        stash_path = stash_idf_deps(port, board)
        shutil.rmtree(build_path, ignore_errors=True)
    source_dir = prepare_source(port, board)
    restore_idf_deps(stash_path, port, board)
    port_path = source_dir / "ports" / port
    board_path = port_path / "boards" / board

    if not has_content(source_dir / "lib" / "micropython-lib"):
        say(
            "warning: lib/micropython-lib 未初始化（源码副本里没有内容），请先执行：\n"
            "  git -C micropython submodule update --init lib/micropython-lib"
        )

    make_mpy_cross(source_dir)

    if custom_board:
        ensure_board(board_config, args.board, port_path)
        ensure_i18n(args.board, board_path)

    # 检查模块
    ensure_modules(board_config, port_path)

    # 编译配置
    prefix = ""
    mpconfigboard_cmake = board_path / "mpconfigboard.cmake"
    ensure_lvgl_fonts(board_config, mpconfigboard_cmake)
    with open(mpconfigboard_cmake, "a", encoding="utf-8") as f:
        mpconfigboard = mpconfigboard_cmake.read_text()

        # 将模块加入编译配置
        writeline(
            f,
            "set(MICROPY_FROZEN_MANIFEST ${MICROPY_BOARD_DIR}/manifest.py)",
            mpconfigboard,
        )

        # 特定配置
        if port == "esp32":
            idf_path = ensure_espidf(os.environ.get("ESPIDF_DIR"))
            prefix = f'. "{idf_path / "export.sh"}" >/dev/null && '
            ensure_idf_deps(board_config, port_path)
            ensure_sdkconfig(board_config, port_path)
            if (board_path / "sdkconfig.board").exists():
                writeline(
                    f,
                    "list(APPEND SDKCONFIG_DEFAULTS ${MICROPY_BOARD_DIR}/sdkconfig.board)",
                    mpconfigboard,
                )

    # 修复 MICROPY_HW_BOARD_NAME 重复定义，修改默认 MICROPY_BANNER 显示文本
    mpconfigboard_h = board_path / "mpconfigboard.h"
    mpconfigboard = mpconfigboard_h.read_text()
    undef = "#ifdef MICROPY_HW_BOARD_NAME\n#undef MICROPY_HW_BOARD_NAME\n#endif\n"
    if not mpconfigboard.startswith(undef):
        mpconfigboard_h.write_text(undef + mpconfigboard, encoding="utf-8")
    with open(mpconfigboard_h, "a", encoding="utf-8") as f:
        writeline(
            f,
            '#define MICROPY_BANNER_NAME_AND_VERSION "MicroPython v" MICROPY_VERSION_STRING_BASE " on " MICROPY_BUILD_DATE',
            mpconfigboard,
        )
        if board_config.get("banner") is not None:
            writeline(
                f,
                f'#define MICROPY_BANNER_MACHINE "{board_config["banner"]}"',
                mpconfigboard,
            )

    # 开始编译
    firmware_path = make_board(prefix, board_config, port_path)

    # 合并 romfs / 分区 raw data
    board_dir = BOARDS_DIR / Path(args.board)
    if firmware_path and firmware_path.exists() and board_dir.is_dir():
        firmware_path = (
            make_merged_firmware(prefix, board_dir, firmware_path) or firmware_path
        )

    if not firmware_path or not firmware_path.exists():
        return

    say(f"\nBuilt into {firmware_path.parent.relative_to(REPO)}")
    say(f" {firmware_path}")

    # 部署
    if args.deploy:
        say(f"deploying {args.board}")
        run(['python3', str(REPO / "deploy.py"), args.board])

    # 发布
    if args.release:
        release_path = RELEASE_DIR / port
        release_path.mkdir(parents=True, exist_ok=True)
        firmware_zip = (
            release_path / f"{board}_{datetime.now().strftime('%Y-%m-%d')}.zip"
        )
        with zipfile.ZipFile(firmware_zip, "w", zipfile.ZIP_DEFLATED) as zf:
            zf.write(firmware_path, arcname=os.path.basename(firmware_path))
        say(f"\nReleased into {release_path.relative_to(REPO)}")
        say(f" {firmware_zip}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="MicroPython firmware builder.")
    parser.add_argument("board", help="board")
    parser.add_argument("--variant")
    parser.add_argument("--modules", help="comma list: short names, full paths")
    parser.add_argument(
        "--clean", action="store_true", help="clean build cache before building"
    )
    parser.add_argument("--deploy", action="store_true")
    parser.add_argument("--release", action="store_true")
    args = parser.parse_args()

    try:
        build(args)
    except KeyboardInterrupt:
        say("\ncancelled")
