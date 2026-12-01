# Gitee 发布镜像

把 GitHub Actions 构建好的安装包同步一份到 Gitee，方便国内用户下载。
Gitee 免费版不提供 CI，所以**只构建一次（GitHub），资产复制过去**，不重复打包。

- 自动：推送 `v*` tag 后，`release.yml` 发布完 GitHub Release，紧接着把资产镜像到 Gitee。
- 手动：`Sync Gitee Release` workflow，用于补历史版本或重试失败的同步。

> 重要：Gitee 仓库 `ubibot-open/ubibot-serial-sync` 是**独立维护的中文版**
> （commit 与 README 都和 GitHub 不同）。脚本只创建/更新 Release 并上传附件，
> **不会 push 代码、分支或 tag**。

---

## 1. 一次性配置

1. **生成 Gitee 私人令牌**
   Gitee → 设置 → 私人令牌 → 生成新令牌，勾选 `projects`（仓库读写）即可。
   令牌必须属于对 `ubibot-open/ubibot-serial-sync` 有写权限的账号
   （现有 Release 的作者是 `hope2012` / `1kbyte`）。

2. **加到 GitHub Secrets**
   仓库 → Settings → Secrets and variables → Actions → New repository secret：
   - Name: `GITEE_TOKEN`
   - Value: 上一步的令牌

3. 不需要改代码。仓库地址硬编码为 `ubibot-open/ubibot-serial-sync`；
   如果要镜像到别处，改两个 workflow 里的 `--gitee-owner` / `--gitee-repo`。

---

## 2. 以后每个版本（自动）

```text
push tag vX.Y.Z.W
  └─ release.yml
       ├─ prepare / build-windows / build-macos / build-linux
       ├─ publish          → GitHub Release
       └─ publish-gitee    → Gitee Release（同一个 tag，同一批资产）
```

- 没配 `GITEE_TOKEN`：`publish-gitee` 输出 warning 并跳过，**不会**让 GitHub Release 失败。
- 同步失败：workflow 会标红；修好后在 Actions 里 **Re-run failed jobs**。
  脚本是幂等的，已经上传过的文件会按名字跳过，不会重复上传。
- 镜像的是 8 个文件（4 个带版本号 + 4 个固定名），与 GitHub Release 一致。

---

## 3. 补历史版本（手动）

### 在 GitHub 上点

Actions → **Sync Gitee Release** → Run workflow：

| 输入 | 说明 |
|---|---|
| `tag` | 要补的 GitHub Release tag，例如 `v0.9.3.1` |
| `assets` | `all`（默认，8 个文件）或 `versioned`（只传带版本号的 4 个） |
| `update_body` | 用 GitHub 的发布说明覆盖 Gitee 上已有的描述 |
| `replace` | 删除并重新上传已存在的同名附件 |
| `dry_run` | 只打印计划，不创建/上传（不需要 token） |

建议先 `dry_run=true` 跑一次，确认要传的文件，再跑正式同步。

### 在本机跑

```bash
# Git Bash / macOS / Linux
GITEE_TOKEN=... python3 scripts/sync_gitee_release.py --tag v0.9.3.1

# 先看计划
python3 scripts/sync_gitee_release.py --tag v0.9.3.1 --dry-run

# 用已经下载好的文件（例如 release workflow 的 dist/）
GITEE_TOKEN=... python3 scripts/sync_gitee_release.py --tag v0.9.3.1 --assets-dir dist
```

```powershell
# Windows PowerShell
$env:GITEE_TOKEN = "..."
python scripts/sync_gitee_release.py --tag v0.9.3.1
```

---

## 4. 中文发布说明

脚本按以下顺序取 Gitee Release 的描述：

1. `--body-file <path>`
2. `docs/release-notes/<tag>.zh.md`（例如 `docs/release-notes/v0.9.3.1.zh.md`）
3. `--body "<text>"`
4. GitHub Release 的 body（通常是 `Full Changelog` 链接）
5. 默认一行中文

想给某个版本写中文说明，就在发版前加一个 `docs/release-notes/vX.Y.Z.W.zh.md` 并提交到 tag 上。
已经发布的 Release 用 `--update-body` 覆盖。

---

## 5. 实测限制与坑

### 5.1 Gitee 不支持 `/releases/latest/download/<file>`

实测：

```text
https://gitee.com/ubibot-open/ubibot-serial-sync/releases/latest/download/UbiBotSerialAssistant-windows-x64-setup.exe
  → 302 /repository/archive/latest/download/... → 404
```

**当前中文 README 的下载表格用的正是这个格式，所以链接是坏的。**

可用的格式（实测 302 → foruda CDN → 200）：

```text
https://gitee.com/{owner}/{repo}/releases/download/{tag}/{filename}
```

“始终最新”的选择：

| 方案 | 说明 |
|---|---|
| `https://gitee.com/{owner}/{repo}/releases/latest` | 实测会 302 到最新 tag 的 Release 页面，用户再点文件。最省事，但不是直链。 |
| 自己域名做 302（推荐长期） | 例如 `https://www.ubibot.cn/download/serial-assistant/windows/setup.exe` 302 到当前版本的 Gitee 直链。链接稳定，也方便以后换源。 |
| 固定 `latest` Release | 每次删掉旧附件再传固定名文件；直链可用，但每版重复上传、多占一份空间。 |

建议：中文 README 先改成“发布页面”链接，长期用 `ubibot.cn` 的下载跳转。

### 5.2 容量

Gitee 免费套餐对仓库容量、单文件大小有限制（以你当前套餐的官方说明为准）。
当前最大包约 34 MB（Linux AppImage），远低于常见的单文件上限。
每个版本：

- `--assets all`：8 个文件，约 145 MB（固定名和带版本号的是同一份内容）。
- `--assets versioned`：4 个文件，约 73 MB。

空间紧张就用 `--assets versioned`。历史版本不会自动清理。

### 5.3 tag 与代码

Gitee 上没有 `v0.9.2.1` / `v0.9.3.1` 这些 tag（只有到 `v0.9.1.2`）。
脚本遇到不存在的 tag 时，会用 `--target-commitish`（默认 `master`）创建。
如果希望 tag 指向特定 commit，传 `--target-commitish <sha>`。
**脚本不会 push 代码**，所以 Gitee 上的代码版本仍由你们自己维护。

### 5.4 同名附件

Gitee 允许同名附件。脚本默认按名字跳过已存在的文件；
需要覆盖时用 `--replace`（先 DELETE 再上传）。

---

## 6. 安全

- `GITEE_TOKEN` 只放在 GitHub Secrets，不要提交到仓库，也不要贴到聊天/工单里。
- 用最小权限（`projects`），定期轮换；人员变动时撤销。
- 脚本日志只打印 API 路径，不打印带 `access_token` 的完整 URL。

---

## 7. 与应用内更新的关系（后续可选项）

目前 `SoftwareUpdateClient` 只查 GitHub Releases（`api.github.com`）。
国内用户从 Gitee 下载，但自动更新仍走 GitHub，可能慢或失败。
后续可以：

- 加 Gitee 作为备用更新源（Gitee API `GET /repos/{owner}/{repo}/releases/latest` 可用），或
- 让更新检查走 `ubibot.cn` 的元数据/跳转接口，统一控制下载源。

这不在本次“发布镜像”范围内，但建议排进后续计划。

---

## 8. 涉及的文件

| 文件 | 作用 |
|---|---|
| `scripts/sync_gitee_release.py` | 同步脚本（GitHub Release → Gitee Release） |
| `.github/workflows/sync-gitee.yml` | 手动补版本 / 重试 |
| `.github/workflows/release.yml` | 新增 `publish-gitee` job，tag 发布后自动镜像 |
