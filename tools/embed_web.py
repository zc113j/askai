#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
"""构建期工具：把 web/ 下的前端文件转成 C 字节数组。

用法:
    embed_web.py <输出 .h> <变量前缀> <文件1> <文件2> ...

生成:
    static const unsigned char <prefix>_<NAME>[] = { ... };
    static const unsigned int  <prefix>_<NAME>_len = ...;

不依赖 Python 运行时——只在编译时用一次，产物是纯 C。
"""
import os
import sys


def to_ident(name: str) -> str:
    """把文件名转成合法 C 标识符（大写，非字母数字变下划线）。"""
    out = []
    for ch in name.upper():
        out.append(ch if ch.isalnum() else '_')
    ident = ''.join(out)
    if ident and ident[0].isdigit():
        ident = '_' + ident
    return ident


def main() -> int:
    if len(sys.argv) < 4:
        sys.stderr.write(__doc__)
        return 2

    out_path = sys.argv[1]
    prefix = sys.argv[2]
    inputs = sys.argv[3:]

    chunks = []
    chunks.append('/* 自动生成，请勿手工编辑。由 embed_web.py 在构建时产生。 */')
    chunks.append('#include <stddef.h>')
    chunks.append('#ifndef ASKAI_EMBED_WEB_H')
    chunks.append('#define ASKAI_EMBED_WEB_H')
    chunks.append('')

    table = []

    for src in inputs:
        name = os.path.basename(src)
        ident = to_ident(name)
        with open(src, 'rb') as f:
            data = f.read()

        chunks.append('/* %s  (%d bytes) */' % (name, len(data)))
        chunks.append('static const unsigned char %s_%s[] = {' % (prefix, ident))

        line = '    '
        for i, b in enumerate(data):
            piece = '%d,' % b
            line += piece
            if (i + 1) % 20 == 0:
                chunks.append(line)
                line = '    '
        if line.strip():
            chunks.append(line)
        if not data:
            chunks.append('    0')
        chunks.append('};')
        chunks.append('static const unsigned int %s_%s_len = %du;'
                      % (prefix, ident, len(data)))
        chunks.append('')

        table.append((name, ident, len(data)))

    chunks.append('typedef struct {')
    chunks.append('    const char *name;')
    chunks.append('    const unsigned char *data;')
    chunks.append('    unsigned int len;')
    chunks.append('} %s_entry;' % prefix)
    chunks.append('')
    chunks.append('static const %s_entry %s_table[] = {' % (prefix, prefix))
    for name, ident, _ in table:
        chunks.append('    { "%s", %s_%s, %s_%s_len },' % (name, prefix, ident, prefix, ident))
    chunks.append('};')
    chunks.append('static const unsigned int %s_count = %du;'
                  % (prefix, len(table)))
    chunks.append('')
    chunks.append('#endif /* ASKAI_EMBED_WEB_H */')
    chunks.append('')

    text = '\n'.join(chunks).encode('utf-8')

    # 内容没变就不重写，避免无谓的重新编译
    old = None
    try:
        with open(out_path, 'rb') as f:
            old = f.read()
    except OSError:
        pass
    if old != text:
        os.makedirs(os.path.dirname(os.path.abspath(out_path)) or '.', exist_ok=True)
        with open(out_path, 'wb') as f:
            f.write(text)

    return 0


if __name__ == '__main__':
    sys.exit(main())
