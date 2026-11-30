"""Make a Chinese report and a per-boot CSV from a radio-audit result directory."""

import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import re
from statistics import median


def first_time(log, pattern):
    line = re.search(r"(?m)^\[\s*(\d+\.\d+)\][^\n]*" + pattern, log)
    return round(float(line[1]), 3) if line else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    root = parser.parse_args().directory
    events = []
    for line in (root / "events.jsonl").read_text(encoding="utf-8").splitlines():
        try:
            events.append(json.loads(line))
        except json.JSONDecodeError:
            continue
    start = next(event for event in events if event["event"] == "start")
    summary = next((event for event in events if event["event"] == "summary"), None)
    results = [event for event in events if event["event"] == "boot_result"]
    columns = (
        "round", "time", "boot_id", "new_boot", "wlan_present", "ssid", "ipv4",
        "gateway", "ssh_ok", "ssh_verified_s", "hci_reply", "reset_result",
        "pad_bonded", "pad_connected", "gamepad", "source", "kernel",
        "association_from_kernel_s", "dhcp_from_kernel_s", "bt_reset_from_kernel_s",
    )
    with (root / "boot-results.csv").open("w", encoding="utf-8-sig", newline="") as f:
        writer = csv.DictWriter(f, fieldnames=columns, extrasaction="ignore")
        writer.writeheader()
        for row in results:
            log = root / f"{row['round']:03d}-{row['source']}.log"
            body = log.read_text(encoding="utf-8") if log.exists() else ""
            row["association_from_kernel_s"] = first_time(body, r"wlan0: CTRL-EVENT-CONNECTED")
            row["dhcp_from_kernel_s"] = first_time(body, r"dhcp4 \(wlan0\):.*address=")
            row["bt_reset_from_kernel_s"] = first_time(body, r"bt_test > 04 0E")
            writer.writerow(row)
    booted = [row for row in results if row["new_boot"]]
    ssids = Counter(row["ssid"] for row in booted if row["ssid"])
    ssh_up = [row for row in booted if row["ssh_ok"]]
    delays = [row["ssh_verified_s"] for row in ssh_up]
    problems = [row for row in results if not row["ssh_ok"] or row["hci_reply"] != "yes"]
    aborted = next((event for event in events if event["event"] == "aborted"), None)
    state = "已停止" if aborted else ("已完成" if summary else "进行中")
    report = [
        "# Zero 3W 夜间无线验收", "",
        f"{state}。开始于 {start['time']}。已执行 {len(results)} 轮，确认 {len(booted)} 次新启动，目标 {start['count']} 轮。",
        "", "| 指标 | 实测 |", "| --- | --- |",
        f"| 触发方式 | 软件重启 |",
        f"| 实际断电上电 | 0 次 |",
        f"| Wi-Fi 关联加 IPv4 | {sum(bool(row['ssid'] and row['ipv4']) for row in booted)}/{len(booted)} |",
        f"| SSH 实际登录 | {len(ssh_up)}/{len(results)} 轮 |",
        f"| HCI 版本应答 | {sum(row['hci_reply'] == 'yes' for row in booted)}/{len(booted)} |",
        f"| 手柄实际在线 | {sum(row['gamepad'] == 'state=online online=1' for row in booted)} 次 |",
        f"| SSID 分布 | {', '.join(f'{ssid} × {count}' for ssid, count in ssids.items()) or '待测'} |",
    ]
    if delays:
        report += [f"| 从重启请求到 SSH 登录 | 中位数 {median(delays):.2f} 秒，最长 {max(delays):.2f} 秒 |"]
    if summary:
        probe_label = "轮间 SSH 握手探测" if aborted else "轮间及最后持续运行的 SSH 握手探测"
        report += [
            f"| {probe_label} | 成功 {summary['out_of_reboot_ssh_samples_up']}，失败 {summary['out_of_reboot_ssh_samples_down']} |",
            "", f"结束于 {summary['time']}。",
        ]
    if problems:
        report += ["", "## 异常轮次", ""]
        for row in problems:
            label = f"{row['round']:03d}"
            report.append(f"- 第 {row['round']} 轮，"
                          f"{'已确认新启动' if row['new_boot'] else '未取得新 boot ID'}，"
                          f"SSH {'成功' if row['ssh_ok'] else '失败'}，"
                          f"HCI 应答 {row['hci_reply'] or '没有记录'}。"
                          f"[探测日志]({label}-{row['source']}.log) · [启动串口]({label}-console.log)")
    report += [
        "", "原始数据见 [逐轮表](boot-results.csv) 和 [事件日志](events.jsonl)。",
        "手柄在线项需要开着的实物发起回连，并成功打开输入设备。", "",
    ]
    (root / "验收结果.md").write_text("\n".join(report), encoding="utf-8")


if __name__ == "__main__":
    main()
