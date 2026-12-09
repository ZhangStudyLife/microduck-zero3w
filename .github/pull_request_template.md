## 改动摘要

- 目的与影响范围：
- 相关 Issue / 里程碑：

## 0.2.0+ 强门禁核对（合并前必勾）

- [ ] 已通读并严格遵守根目录 `AGENTS.md` 与 `docs/architecture.md` 的架构与硬件约束（含 RK3566 1 GB RAM / 78 ℃ 红线、语音 `--threads 1`、`microduck-control` 默认禁用）
- [ ] 已通过本地门禁：`tools/dev/verify.ps1 -Strict -ViewE2E` 或 `bash tools/dev/verify.sh --view-e2e`（含 `arch-check`、单测、Ruff、`view-e2e`）
- [ ] 如改动 C++ 代码：已通过 `-Wall -Wextra -Wformat=2 -Werror -fsanitize=address,undefined` 构建与全量 `ctest`（不降低 `gcovr` 75% 覆盖率棘轮）
- [ ] 如改动端侧运行/性能/语音/摄像头/IMU：已附带 `tools/board/hil_bench.py` 实测或 `--baseline` 对比摘要（无退化）
- [ ] 确认未通过删测试、放宽阈值或全局关闭 lint 规则来凑绿灯，且未提交任何本地凭据或临时报告

## 验证输出证据

```text
（粘贴实际执行的验证命令、退出码与关键结果）
```
