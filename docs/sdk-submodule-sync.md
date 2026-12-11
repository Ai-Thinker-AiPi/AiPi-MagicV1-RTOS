# SDK 子仓版本核对与对齐（SOP）

本工程依赖两个子仓，升级或排查问题前先按本文核对，避免"父仓记录 A、实际跑 B"或误切旧分支。

| 子仓 | 路径 | 远端 | 当前 pin |
|---|---|---|---|
| AiPi-OS-Lib | `libs/aipi-os` | `Ai-Thinker-AiPi/AiPi-OS-Lib` | `aipi-os-beta-v0.0.13`（`6ce0bcd`） |
| bouffalo_sdk | `os` | `bouffalolab/bouffalo_sdk` | `v2.3.40`（`a1ff6ad1`） |

## 一、核对（只读）

```bash
# 1) 父仓记录的 gitlink 与工作区实际 checkout 是否一致（有 '+' 前缀即为漂移）
git submodule status

# 2) 子仓内部是否干净、当前在什么分支/标签
git submodule foreach --quiet 'echo "--- $name"; git status --porcelain | head -5; git log -1 --format="%h %d %s"'

# 3) 与远端比对（网络只读）
git -C libs/aipi-os ls-remote origin refs/heads/main
git -C os            ls-remote origin refs/heads/master
```

判读要点：

- `git submodule status` 行首**空格**＝一致；`+`＝工作区与父仓记录不符；`-`＝未初始化；
- 子仓是 **detached 在标签**上属正常（父仓按 commit pin，不跟分支）；
- `annotated tag` 的 `ls-remote` 哈希是**标签对象**，与它指向的 commit 不同属正常（`git -C <sub> rev-parse <tag>^{commit}` 可看真实 commit）。

## 二、对齐

```bash
# 拉取远端（含标签）
git -C libs/aipi-os fetch --tags origin
git -C os            fetch --tags origin

# 把本地分支快进到远端最新（不影响 detached HEAD 与构建）
git -C libs/aipi-os branch -f main origin/main
git -C os            branch -f master origin/master

# 升级 SDK 的正式做法：切到目标标签，再在父仓提交 gitlink
git -C libs/aipi-os checkout aipi-os-beta-v0.0.13
git add libs/aipi-os && git commit -m "chore: bump aipi-os to beta-v0.0.13"
```

注意：

1. **不要**在子仓里改代码——`os/` 与 `libs/aipi-os` 只读，改动一律放本仓 `bsp/`、`app/`、`board/`；
2. 切标签后必须重新 `make` 全量编译验证（ABI 变化会由 `axk_sys_abi_tag()` 在启动时拦住）；
3. 父仓只记录 commit，子仓内部分支指针变化**不会**产生父仓提交。

## 三、本次核对记录（2026-12-11）

```text
libs/aipi-os  HEAD=6ce0bcd (aipi-os-beta-v0.0.13)  == origin/main     ✅
os            HEAD=a1ff6ad1 (v2.3.40)              == origin/master   ✅
两个子仓 git status --porcelain 均为空（无本地改动）                    ✅
已将 libs/aipi-os 本地 main 由 d6f6656 快进到 6ce0bcd（跟踪 origin/main）✅
```
