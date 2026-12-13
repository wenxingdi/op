# -*- coding: utf-8 -*-
"""cleanup_releases.py — 清理 wenxingdi/op 上的历史备份 Release，只保留最近 N 个。

背景：每次 `release_assets.py` 都会在仓库下留一个 `backup-YYYY-MM-DD*` Release，
每个 ~570MB（op-repo.bundle + runtime-snapshot.zip）。日积月累云端冗余极大，
而真正可用的恢复点只需要「最近一个完整备份」。

行为：
  - 只处理 tag 前缀 `backup-` 的 Release，别的 Release 一律不碰。
  - 按 `published_at` 倒序，保留最新 `--keep N`（缺省 1）个，其余逐个 DELETE。
  - 缺省 **dry-run**，只打印将要删除什么；加 `--yes` 才真删。
  - `--purge-tags` 额外删除对应 git tag ref（Release 删了 tag 还在，非必须）。
  - token 走 GCM，不落盘、不打印。

用法:
    python cleanup_releases.py                  # 预演
    python cleanup_releases.py --yes            # 真删（保留 1 个）
    python cleanup_releases.py --keep 2 --yes
    python cleanup_releases.py --yes --purge-tags
"""
import argparse
import json
import os
import subprocess
import sys
import urllib.error
import urllib.request

OWNER_REPO = "wenxingdi/op"
API = "https://api.github.com"
TAG_PREFIX = "backup-"


def token():
    """直调 GCM（本机实证稳定）；git credential fill 在沙箱 shell 会 segfault，仅作兜底。"""
    for gcm in filter(None, [
        os.environ.get("GCM_PATH"),
        r"C:\Users\lc\.workbuddy\binaries\PortableGit\versions\1.2.0\mingw64\bin\git-credential-manager.exe",
        r"D:\Program Files\WorkBuddy\resources\vendor\PortableGit\mingw64\bin\git-credential-manager.exe",
    ]):
        if not os.path.isfile(gcm):
            continue
        r = subprocess.run([gcm, "get"], input="protocol=https\nhost=github.com\n\n",
                           capture_output=True, text=True)
        kv = dict(l.split("=", 1) for l in r.stdout.strip().splitlines() if "=" in l)
        if "password" in kv:
            return kv["password"]
    r = subprocess.run(["git", "credential", "fill"], input="protocol=https\nhost=github.com\n\n",
                       capture_output=True, text=True)
    kv = dict(l.split("=", 1) for l in r.stdout.strip().splitlines() if "=" in l)
    if "password" not in kv:
        sys.exit("未能从 GCM 取到 token")
    return kv["password"]


def api(method, path, tok, timeout=120):
    req = urllib.request.Request(API + path, method=method)
    req.add_header("Authorization", "token " + tok)
    req.add_header("Accept", "application/vnd.github+json")
    req.add_header("X-GitHub-Api-Version", "2022-11-28")
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read() or b"{}")
    except urllib.error.HTTPError as e:
        return e.code, e.read()[:400]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--keep", type=int, default=1, help="保留最近 N 个备份 Release（缺省 1）")
    ap.add_argument("--yes", action="store_true", help="真删；不加则只预演")
    ap.add_argument("--purge-tags", action="store_true", help="顺带删除对应 git tag ref")
    a = ap.parse_args()
    if a.keep < 1:
        sys.exit("--keep 至少为 1（不允许清空云端备份）")

    tok = token()
    code, rels = api("GET", f"/repos/{OWNER_REPO}/releases?per_page=100", tok)
    if code != 200 or not isinstance(rels, list):
        sys.exit(f"列 Release 失败 HTTP {code}: {rels}")
    backups = [r for r in rels if r["tag_name"].startswith(TAG_PREFIX)]
    backups.sort(key=lambda r: r["published_at"], reverse=True)

    total = sum(asset["size"] for r in backups for asset in r.get("assets", []))
    print(f"共 {len(backups)} 个备份 Release，合计 {total/1048576:.0f}MB；保留最近 {a.keep} 个")
    for i, r in enumerate(backups):
        sz = sum(x["size"] for x in r.get("assets", []))
        mark = "KEEP" if i < a.keep else "DEL "
        print(f"  [{mark}] {r['tag_name']:<24} id={r['id']:<12} {r['published_at']}  {sz/1048576:7.0f}MB")

    victims = backups[a.keep:]
    if not victims:
        print("无需清理")
        return
    freed = sum(x["size"] for r in victims for x in r.get("assets", []))
    print(f"\n待删除 {len(victims)} 个，可回收 {freed/1048576:.0f}MB")
    if not a.yes:
        print("（预演模式，未做任何修改；加 --yes 执行）")
        return

    fail = 0
    for r in victims:
        code, resp = api("DELETE", f"/repos/{OWNER_REPO}/releases/{r['id']}", tok)
        ok = code in (200, 204)
        print(f"  删除 Release {r['tag_name']}: {'OK' if ok else f'失败 HTTP {code} {resp}'}")
        fail += 0 if ok else 1
        if a.purge_tags:
            code, resp = api("DELETE", f"/repos/{OWNER_REPO}/git/refs/tags/{r['tag_name']}", tok)
            print(f"    删除 tag {r['tag_name']}: {'OK' if code in (200, 204) else f'跳过 HTTP {code}'}")
    print("完成" if not fail else f"有 {fail} 个删除失败")
    sys.exit(0 if not fail else 1)


if __name__ == "__main__":
    main()
