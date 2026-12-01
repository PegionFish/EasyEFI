#!/bin/bash
# 清理 EasyEFI 测试残留 QEMU（模式避免自匹配 ssh 命令行）。
for p in $(pgrep -f 'qemu-system-x86_64'); do kill -9 "$p" 2>/dev/null; done
for p in $(pgrep -f 'qemu-system-aarch64'); do kill -9 "$p" 2>/dev/null; done
sleep 1
echo "qemu left: $(pgrep -c -f 'qemu-system' 2>/dev/null || echo 0)"
