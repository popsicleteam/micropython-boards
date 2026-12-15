#!/usr/bin/env python3
"""
从 boards/<vendor>/<board>/i18n 下的 YAML 语言文件生成 i18n.py。

使用：
    python3 tools/gen_i18n.py nulllab/iotbit
    python3 tools/gen_i18n.py nulllab/iotbit --out build/esp32/nulllab_iotbit/micropython/ports/esp32/boards/nulllab_iotbit

规则：
    - i18n 目录下每个 <lang>.yml / <lang>.yaml 文件对应一种语言，
      文件名（不含扩展名）即语言 ID，例如 en、zh-hans、zh-hant。
    - 默认输出到源板目录：有 modules 目录时写 modules/i18n.py，
      否则写 i18n.py。
    - 传入 --out 时，输出到指定板目录（例如构建副本），规则相同，
      这样构建时不会修改源板目录里的文件。
"""

import argparse
import ast
import json
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
BOARDS_DIR = REPO / "boards"
DEFAULT_LANGUAGE = "en"

# _messages 数据由生成器填入，其余部分为固定模板。
TEMPLATE = '''\
# 该文件由 tools/gen_i18n.py 生成，请勿手动修改。

_language = "en"

__MESSAGES__

def set_language(lang):
    global _language
    _language = lang

def __getattr__(name):
    if name == "get_language":
        return _language
    if name == "set_language":
        return set_language
    if _language != "en" and name in _messages[_language]:
        return _messages[_language][name]
    elif name in _messages["en"]:
        return _messages["en"][name]
    raise AttributeError(f"module '{__name__}' has no attribute '{name}'")
'''


def parse_args():
    parser = argparse.ArgumentParser(
        description="由 i18n YAML 文件生成 i18n.py",
    )
    parser.add_argument(
        "board",
        help="开发板路径，格式为 <vendor>/<board>，例如 nulllab/iotbit",
    )
    parser.add_argument(
        "-o",
        "--out",
        default=None,
        metavar="DIR",
        help="输出板目录；生成到该目录下的 modules/i18n.py 或 i18n.py，缺省为源板目录",
    )
    return parser.parse_args()


def parse_flat_yaml(text):
    """解析扁平的 `key: value` YAML（PyYAML 不可用时的后备实现）。"""
    result = {}
    for raw_line in text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        key, sep, value = line.partition(":")
        if not sep:
            continue
        key = key.strip()
        value = value.strip()
        if value[:1] in ("'", '"'):
            try:
                value = ast.literal_eval(value)
            except (ValueError, SyntaxError):
                value = value[1:-1]
        else:
            # 去掉未加引号值末尾的行内注释
            comment = value.find(" #")
            if comment != -1:
                value = value[:comment].rstrip()
        result[key] = value
    return result


def load_yaml(path):
    try:
        import yaml
    except ImportError:
        data = parse_flat_yaml(path.read_text(encoding="utf-8"))
    else:
        with open(path, encoding="utf-8") as f:
            data = yaml.safe_load(f) or {}
    if not isinstance(data, dict):
        raise SystemExit(f"{path} 的内容不是一个键值映射")
    return data


def collect_messages(i18n_dir):
    files = sorted(i18n_dir.glob("*.yml")) + sorted(i18n_dir.glob("*.yaml"))
    if not files:
        raise SystemExit(f"{i18n_dir} 下没有找到 YAML 语言文件")

    messages = {}
    for path in files:
        lang = path.stem
        if lang in messages:
            raise SystemExit(f"{i18n_dir} 中存在重复的语言 ID: {lang}")
        messages[lang] = load_yaml(path)

    if DEFAULT_LANGUAGE not in messages:
        raise SystemExit(
            f"{i18n_dir} 缺少 {DEFAULT_LANGUAGE}.yml（{DEFAULT_LANGUAGE} 为默认语言）"
        )

    # 默认语言排在最前面，其余按语言 ID 排序
    ordered = {DEFAULT_LANGUAGE: messages[DEFAULT_LANGUAGE]}
    for lang in sorted(messages):
        if lang != DEFAULT_LANGUAGE:
            ordered[lang] = messages[lang]
    return ordered


def py_str(value):
    return json.dumps(str(value), ensure_ascii=False)


def format_messages(messages):
    lines = ["_messages = {"]
    for lang, table in messages.items():
        lines.append(f"    {py_str(lang)}: {{")
        for key, value in table.items():
            lines.append(f"        {py_str(key)}: {py_str(value)},")
        lines.append("    },")
    lines.append("}")
    return "\n".join(lines)


def resolve_output(board_dir):
    modules_dir = board_dir / "modules"
    if modules_dir.is_dir():
        return modules_dir / "i18n.py"
    return board_dir / "i18n.py"


def main():
    args = parse_args()

    board_dir = BOARDS_DIR / args.board
    if not board_dir.is_dir():
        raise SystemExit(f"找不到开发板目录: {board_dir}")

    i18n_dir = board_dir / "i18n"
    if not i18n_dir.is_dir():
        raise SystemExit(f"找不到 i18n 目录: {i18n_dir}")

    messages = collect_messages(i18n_dir)
    content = TEMPLATE.replace("__MESSAGES__", format_messages(messages))

    out_dir = board_dir if args.out is None else Path(args.out)
    output = resolve_output(out_dir)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(content, encoding="utf-8")

    languages = ", ".join(messages)
    print(f"已生成 {output}（语言: {languages}）")


if __name__ == "__main__":
    sys.exit(main())
