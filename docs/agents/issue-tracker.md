# Issue 追踪：GitHub

本仓库的 Issue 与规格说明保存在 `Dengdxx/PhaseChord` 的 GitHub Issues 中，统一通过 `gh` CLI 操作。

## 常用操作

- **创建 Issue**：`gh issue create --title "..." --body "..."`，多行正文使用 heredoc 或文件输入。
- **查看 Issue**：`gh issue view <number> --json number,title,body,labels,comments`。
- **列出 Issue**：`gh issue list --state open --json number,title,body,labels,comments --jq '[.[] | {number, title, body, labels: [.labels[].name], comments: [.comments[].body]}]'`，按需配合 `--label` 与 `--state` 过滤。
- **关联子 Issue**：`gh issue create --parent <parent> ...`，或事后执行 `gh issue edit <parent> --add-sub-issue <child>`（`gh` 2.94+）。旧版 `gh` 调用 `gh api --method POST repos/<owner>/<repo>/issues/<parent>/sub_issues -F sub_issue_id=<child-db-id>`（使用数字数据库 ID，见下方阻塞关系）；不支持 sub-issues 时，在子 Issue 正文首行写 `Part of #<parent>`。
- **阻塞关系（Blocking）**：优先使用 GitHub 原生 issue dependencies，执行 `gh issue create --blocked-by <n>,<n> ...` 或 `gh issue edit <child> --add-blocked-by <blocker>`（`gh` 2.94+）。旧版 `gh` 调用 `gh api --method POST repos/<owner>/<repo>/issues/<child>/dependencies/blocked_by -F issue_id=<blocker-db-id>`，其中 `<blocker-db-id>` 为阻塞项的数字数据库 ID（`gh api repos/<owner>/<repo>/issues/<n> --jq .id`，不是 `#number` 或 `node_id`）。不可用时回退到子 Issue 正文首行写 `Blocked by: #<n>, #<n>`；所有阻塞项关闭后视为解除阻塞。
- **统计未关闭阻塞项**：`gh api repos/<owner>/<repo>/issues/<n> --jq .issue_dependencies_summary.blocked_by`（仅计未关闭项，0 表示可启动）。若使用 `gh issue view <n> --json blockedBy`，需过滤已关闭项：`--jq '[.blockedBy.nodes[] | select(.state == "OPEN")] | length'`。
- **评论**：`gh issue comment <number> --body "..."`。
- **增删标签**：`gh issue edit <number> --add-label "..."` / `--remove-label "..."`。
- **关闭**：先用 `gh issue comment <number> --body "..."` 说明原因，再执行 `gh issue close <number>`（对已关闭 Issue 执行 `gh issue close --comment` 会静默丢弃评论）。

`gh` 在当前仓库内会自动从 `git remote -v` 识别目标仓库。每次会话首次创建 Issue 前，先用 `gh repo view --json nameWithOwner` 确认目标为 `Dengdxx/PhaseChord`，避免误写入其他仓库。

## 将 PR 作为 triage 入口

**外部 PR 作为 triage 入口：关闭（off）。**（若后续需要将外部 PR 纳入 `/triage` 队列，可改为开启。）

开启时按以下 `gh pr` 对应命令处理：

- **查看 PR**：`gh pr view <number>`、`gh pr view <number> --comments`（非 TTY 下 `--comments` 只输出评论，不含正文）以及 `gh pr diff <number>`。
- **筛选外部 PR**：`gh api --paginate 'repos/{owner}/{repo}/pulls?state=open' --jq '.[] | select(.author_association | IN("OWNER","MEMBER","COLLABORATOR") | not) | {number, title, author: .user.login, author_association, labels: [.labels[].name]}'`。
- **评论 / 打标 / 关闭**：`gh pr comment`、`gh pr edit --add-label`/`--remove-label`、`gh pr close`。

GitHub 中 Issue 与 PR 共用编号空间；遇到裸编号 `#42` 时，先尝试 `gh pr view 42`，再回退 `gh issue view 42`。

## 技能动词映射

- **发布到 Issue 追踪系统（publish to the issue tracker）**：创建一条 GitHub Issue。
- **获取对应工单（fetch the relevant ticket）**：按上方“查看 Issue”命令读取。

## Wayfinder 操作

供 `/wayfinder` 使用：以单个主 Issue 作为 map，子 Issue 作为 child ticket。

- **Map**：带 `wayfinder:map` 标签的单个 Issue，正文维护 Notes / Decisions-so-far / Fog，创建命令 `gh issue create --label wayfinder:map`。
- **Child ticket**：作为 map 的 sub-issue 关联（不支持时加入 map 的任务列表并在首行写 `Part of #<map>`），附加 `wayfinder:<type>`（`research` / `prototype` / `grilling` / `task`），认领后指派给执行者。
- **阻塞关系**：同上方“阻塞关系”约定。
- **Frontier 查询**：按 map 顺序列出未指派且无未关闭 blocker 的 open sub-issue：`gh api --paginate repos/{owner}/{repo}/issues/<map>/sub_issues --jq '.[] | select(.state == "open" and (.assignees | length) == 0 and .issue_dependencies_summary.blocked_by == 0) | "#\(.number) \(.title)"'`（无 sub-issues 时改为读取 map 任务列表并过滤）。
- **认领**：`gh issue edit <n> --add-assignee @me`，作为会话首次写操作。
- **结项**：`gh issue comment <n> --body "<answer>"`，然后 `gh issue close <n>`，并在 map 的 Decisions-so-far 追加结论摘要与链接。
