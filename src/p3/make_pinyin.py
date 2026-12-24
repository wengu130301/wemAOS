#!/usr/bin/env python3
"""重新生成 p3/pinyin_data.h（需要 p3/tools/pinyin_dict_notone.js）。"""
import re, json
from pathlib import Path
ROOT = Path(__file__).resolve().parent
s = (ROOT / "tools/pinyin_dict_notone.js").read_text(encoding="utf-8-sig")
d = json.loads(re.search(r"pinyin_dict_notone\s*=\s*(\{.*?\});", s, re.S).group(1))
MAXC = 10
sy, chars = [], []
for k in sorted(d.keys()):
    if not k.isalpha() or not k.isascii():
        continue
    cps = [ord(c) for c in d[k]][:MAXC]
    if cps:
        sy.append((k, len(chars), len(cps)))
        chars.extend(cps)
out = ["/* 由 p3/make_pinyin.py 生成：拼音音节 -> 候选汉字（高频在前，最多 %d 个）\n" % MAXC,
       " * 数据来源: sxei/pinyinjs (MIT) pinyin_dict_notone.js\n */\n",
       "#ifndef P3_PINYIN_DATA_H\n#define P3_PINYIN_DATA_H\n",
       "typedef struct { char py[8]; u16 off; u8 n; } p3_py_syl;\n",
       "static const p3_py_syl g_py_syls[] = {\n"]
for k, off, n in sy:
    out.append('  {"%s",%d,%d},\n' % (k, off, n))
out.append("};\n#define P3_PY_NSYL ((int)(sizeof(g_py_syls)/sizeof(g_py_syls[0])))\n")
out.append("static const u32 g_py_chars[] = {\n")
for i in range(0, len(chars), 16):
    out.append("  " + ",".join(str(c) for c in chars[i:i + 16]) + ",\n")
out.append("};\n#endif\n")
(ROOT / "pinyin_data.h").write_text("".join(out))
print("generated p3/pinyin_data.h:", len(sy), "syllables,", len(chars), "chars")
