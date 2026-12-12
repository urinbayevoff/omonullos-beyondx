#!/usr/bin/env python3
"""daraxt: the omonullOS system tree.

The tree lives in docs/daraxt/daraxt.md (written by hand). Each node there
names the repo files it owns. The change history of a node is not stored:
it is read from git when asked (every commit that touched the node's files),
plus manual notes in docs/daraxt/qaydlar.jsonl for changes made on the phone
outside git (a binary installed, a config edited).

    daraxt.py daraxt                 the whole tree, one line per node
    daraxt.py korsat ID              one node: what, why, risk, files, history
    daraxt.py qayer PATH...          which node owns a file
    daraxt.py tarix [ID] [-n N]      recent changes (of one node, or all)
    daraxt.py qayd ID "what" --sabab "why" [--kim WHO]
                                     note a change made outside git
    daraxt.py tekshir [--telefon]    check the tree: ids, files, coverage
    daraxt.py html [OUT]             write docs/daraxt/daraxt.html

Who changed something comes from the commit: author, Co-Authored-By, or a
`Daraxt-Kim:` trailer. Why comes from a `Sabab:` trailer, else the first
paragraph of the commit body, else the subject.
"""
import argparse
import datetime as dt
import fnmatch
import json
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TREE = os.path.join(ROOT, "docs/daraxt/daraxt.md")
NOTES = os.path.join(ROOT, "docs/daraxt/qaydlar.jsonl")
HTML = os.path.join(ROOT, "docs/daraxt/daraxt.html")
# Per-project settings live in the tree file's first lines, as
#   <!-- daraxt: since=2026-10-14 upstream=ztOS owner=Omonulloh,urinbayevoff -->
# since: history older than this is not read; upstream: the label for authors who are
# neither the owner nor Claude (people of the project this one forked); owner: the owner's
# git names. The same script then serves every repo that has a docs/daraxt/daraxt.md.
CONF = {"since": "", "upstream": "", "owner": "Omonulloh,urinbayevoff"}
CONF_RE = re.compile(r"<!--\s*daraxt:(.*?)-->")

RISK = {
    "qizil": ("🔴", "faqat «ha» bilan"),
    "toq-sariq": ("🟠", "ehtiyot: avval egasiga ayt"),
    "sariq": ("🟡", "zaxira bilan o'zgartirsa bo'ladi"),
    "yashil": ("🟢", "erkin"),
}
LEVELS = {2: "qism", 3: "shox", 4: "novda", 5: "barg", 6: "barg"}
HEAD = re.compile(r"^(#{2,6})\s+(.*?)\s*\{#([a-z0-9][a-z0-9._-]*)\}\s*$")
FIELD = re.compile(r"^-\s+\*\*([^*]+?):\*\*\s*(.*)$")
TICK = re.compile(r"`([^`]+)`")
KEYS = {
    "xavf": "xavf", "kirish": "kirish", "fayllar": "fayllar",
    "telefonda": "telefonda", "nima": "nima", "nega": "nega",
    "bog'liq": "boglik", "holat": "holat", "ehtiyot": "ehtiyot",
}


# ---------- reading the tree ----------

def load_tree(path=TREE):
    nodes, order, stack, cur, errors = {}, [], [], None, []
    with open(path, encoding="utf-8") as f:
        lines = f.read().splitlines()
    for line in lines[:10]:
        m = CONF_RE.search(line)
        if m:
            for kv in m.group(1).split():
                k, _, v = kv.partition("=")
                if k in CONF:
                    CONF[k] = v
    for no, line in enumerate(lines, 1):
        m = HEAD.match(line)
        if m:
            lvl, title, nid = len(m.group(1)), m.group(2), m.group(3)
            while stack and stack[-1][0] >= lvl:
                stack.pop()
            parent = stack[-1][1] if stack else None
            if nid in nodes:
                errors.append(f"{no}: id takrorlangan: {nid}")
            cur = {"id": nid, "nom": title, "daraja": lvl, "turi": LEVELS[lvl],
                   "ota": parent, "bolalar": [], "qator": no, "matn": []}
            nodes[nid] = cur
            order.append(nid)
            if parent:
                nodes[parent]["bolalar"].append(nid)
            stack.append((lvl, nid))
            continue
        if line.startswith("#") and re.match(r"^#{2,6}\s", line):
            errors.append(f"{no}: sarlavhada {{#id}} yo'q: {line.strip()}")
            cur = None
            continue
        if cur is None:
            continue
        fm = FIELD.match(line)
        if fm and fm.group(1).strip().lower() in KEYS:
            key = KEYS[fm.group(1).strip().lower()]
            cur[key] = fm.group(2).strip()
            cur["_last"] = key
        elif line.startswith("  ") and cur.get("_last") and line.strip():
            cur[cur["_last"]] += " " + line.strip()  # wrapped field line
        elif line.strip():
            cur["matn"].append(line.strip())
            cur["_last"] = None
        else:
            cur["_last"] = None
    for n in nodes.values():
        n.pop("_last", None)
        n["matn"] = " ".join(n["matn"])
        n["fayllar_l"] = TICK.findall(n.get("fayllar", ""))
        n["telefonda_l"] = TICK.findall(n.get("telefonda", ""))
        n["boglik_l"] = TICK.findall(n.get("boglik", ""))
        x = n.get("xavf", "")
        n["xavf_k"] = next((k for k in RISK if x.lower().startswith(k)), None)
    for nid in order:  # risk is inherited from the parent when not given
        n = nodes[nid]
        if not n["xavf_k"] and n["ota"]:
            n["xavf_k"] = nodes[n["ota"]]["xavf_k"]
            n["xavf_meros"] = True
    return nodes, order, errors


def path_of(nodes, nid):
    out = []
    while nid:
        out.append(nid)
        nid = nodes[nid]["ota"]
    return list(reversed(out))


# ---------- files -> nodes ----------

def glob_re(pat):
    if pat.endswith("/"):
        pat += "**"
    out, i = "", 0
    while i < len(pat):
        c = pat[i]
        if pat.startswith("**/", i):
            out += "(?:.*/)?"
            i += 3
            continue
        if pat.startswith("**", i):
            out += ".*"
            i += 2
            continue
        out += {"*": "[^/]*", "?": "[^/]"}.get(c, re.escape(c))
        i += 1
    return re.compile(out + r"\Z")


class Mapper:
    def __init__(self, nodes):
        self.rules = []
        for n in nodes.values():
            for p in n["fayllar_l"]:
                if p.startswith("/"):
                    continue  # phone paths belong in Telefonda
                lit = len(re.sub(r"[*?]", "", p))
                self.rules.append((lit, p, glob_re(p), n["id"]))
        self.rules.sort(key=lambda r: -r[0])
        self.cache = {}

    def node(self, f):
        if f not in self.cache:
            self.cache[f] = next((r[3] for r in self.rules if r[2].match(f)), None)
        return self.cache[f]


def git(*args):
    return subprocess.run(["git", "-C", ROOT, *args], capture_output=True,
                          text=True, check=True).stdout


def tracked():
    return [f for f in git("ls-files", "-z").split("\0") if f]


# ---------- history ----------

def who(author, email, body):
    m = re.search(r"^Daraxt-Kim:\s*(.+)$", body, re.M)
    if m:
        return m.group(1).strip()
    co = re.search(r"^Co-Authored-By:\s*Claude", body, re.M | re.I)
    a = author.lower()
    owners = [o.strip().lower() for o in CONF["owner"].split(",") if o.strip()]
    if "github-actions" in email or "[bot]" in author:
        return "CI (GitHub Actions)"
    if a == "claude":
        return "Claude (bulut sessiya)"
    if a in owners:
        return "Claude + Omonulloh" if co else "Omonulloh"
    return f"{author} ({CONF['upstream']})" if CONF["upstream"] else author


def why(subject, body):
    m = re.search(r"^(?:Sabab|Why):\s*(.+)$", body, re.M)
    if m:
        return m.group(1).strip()
    paras = [p.strip() for p in re.split(r"\n\s*\n", body) if p.strip()]
    paras = [p for p in paras
             if not re.match(r"^(Co-Authored-By|Signed-off-by|Daraxt-Kim):", p, re.I)]
    if not paras:
        return ""
    s = " ".join(paras[0].split())
    return s if len(s) <= 320 else s[:317].rsplit(" ", 1)[0] + "…"


def git_history(mapper, rev="HEAD"):
    fmt = "%x1e%H%x1f%an%x1f%ae%x1f%as%x1f%s%x1f%b%x1f"
    since = [f"--since={CONF['since']}"] if CONF["since"] else []
    try:
        out = git("log", "--no-merges", *since, f"--format={fmt}",
                  "--name-only", rev)
    except subprocess.CalledProcessError as e:
        sys.exit(f"git log: {e.stderr.strip()}")
    ev = []
    for rec in out.split("\x1e")[1:]:
        parts = rec.split("\x1f")
        if len(parts) < 7:
            continue
        h, an, ae, date, subj, body, files = parts[:7]
        files = [f for f in files.split("\n") if f.strip()]
        by_node = {}
        for f in files:
            by_node.setdefault(mapper.node(f) or "?", []).append(f)
        k, s = who(an, ae, body), why(subj, body)
        for nid, fs in by_node.items():
            ev.append({"sana": date, "node": nid, "kim": k, "nima": subj,
                       "sabab": s, "commit": h[:7], "fayllar": fs})
    return ev


def notes():
    ev = []
    if os.path.exists(NOTES):
        with open(NOTES, encoding="utf-8") as f:
            for line in f:
                if line.strip():
                    ev.append(json.loads(line))
    return ev


def all_events(nodes, rev="HEAD"):
    ev = git_history(Mapper(nodes), rev) + notes()
    ev.sort(key=lambda e: (e["sana"], e.get("commit") or ""), reverse=True)
    return ev


def under(nodes, nid, target):
    while target:
        if target == nid:
            return True
        target = nodes[target]["ota"] if target in nodes else None
    return False


# ---------- commands ----------

def risk_label(n):
    k = n.get("xavf_k")
    return f"{RISK[k][0]} {k}" if k else "?"


def cmd_daraxt(a):
    nodes, order, _ = load_tree()
    for nid in order:
        n = nodes[nid]
        ind = "  " * (n["daraja"] - 2)
        icon = RISK[n["xavf_k"]][0] if n["xavf_k"] else "·"
        nom = n["nom"][2:] if n["nom"][:1] in "🔴🟠🟡🟢" else n["nom"]
        print(f"{ind}{icon} {nom}  [{nid}]")


def print_events(ev, nodes, show_node):
    for e in ev:
        src = e.get("commit") or "qayd"
        nn = f" [{e['node']}]" if show_node else ""
        print(f"  {e['sana']}  {src:7}  {e['kim']}{nn}")
        print(f"      nima: {e['nima']}")
        if e.get("sabab") and e["sabab"] != e["nima"]:
            print(f"      nega: {e['sabab']}")


def cmd_korsat(a):
    nodes, order, _ = load_tree()
    nid = resolve(nodes, a.id)
    n = nodes[nid]
    print(f"{n['nom']}  [{nid}]  — {n['turi']}")
    print("yo'l: " + " → ".join(nodes[x]["nom"].split(" — ")[0] for x in path_of(nodes, nid)))
    print(f"xavf: {risk_label(n)}" + (" (otadan)" if n.get("xavf_meros") else ""))
    for k, lab in (("kirish", "kirish"), ("holat", "holat"), ("nima", "nima"),
                   ("nega", "nega"), ("ehtiyot", "ehtiyot"), ("fayllar", "fayllar"),
                   ("telefonda", "telefonda"), ("boglik", "bog'liq")):
        if n.get(k):
            print(f"{lab}: {n[k]}")
    if n["matn"]:
        print(n["matn"])
    if n["bolalar"]:
        print("bolalar: " + ", ".join(n["bolalar"]))
    ev = [e for e in all_events(nodes) if under(nodes, nid, e["node"])]
    print(f"\ntarix ({len(ev)} ta o'zgarish, oxirgi {min(len(ev), a.n)}):")
    print_events(ev[:a.n], nodes, show_node=bool(n["bolalar"]))


def cmd_qayer(a):
    nodes, _, _ = load_tree()
    m = Mapper(nodes)
    for p in a.paths:
        rel = os.path.relpath(os.path.abspath(p), ROOT) if os.path.exists(p) else p
        nid = m.node(rel)
        if nid:
            print(f"{rel}: {nid} — {nodes[nid]['nom']} ({risk_label(nodes[nid])})")
        else:
            print(f"{rel}: hech qaysi shoxda yo'q")


def cmd_tarix(a):
    nodes, _, _ = load_tree()
    ev = all_events(nodes)
    if a.id:
        nid = resolve(nodes, a.id)
        ev = [e for e in ev if under(nodes, nid, e["node"])]
    print_events(ev[:a.n], nodes, show_node=True)


def cmd_qayd(a):
    nodes, _, _ = load_tree()
    nid = resolve(nodes, a.id)
    e = {"sana": a.sana or dt.date.today().isoformat(), "node": nid,
         "kim": a.kim, "nima": a.nima, "sabab": a.sabab, "commit": None,
         "joy": "telefon"}
    with open(NOTES, "a", encoding="utf-8") as f:
        f.write(json.dumps(e, ensure_ascii=False) + "\n")
    print(f"yozildi: {nid} — {a.nima}")


def cmd_tekshir(a):
    nodes, order, errors = load_tree()
    files = tracked()
    m = Mapper(nodes)
    for n in nodes.values():
        if not n["xavf_k"]:
            errors.append(f"{n['qator']}: xavf yo'q: {n['id']}")
        if n["turi"] != "qism" and not n.get("nima"):
            errors.append(f"{n['qator']}: «Nima» yo'q: {n['id']}")
        for b in n["boglik_l"]:
            if b not in nodes:
                errors.append(f"{n['qator']}: bog'liq id topilmadi: {n['id']} → {b}")
        for p in n["fayllar_l"]:
            if p.startswith("/"):
                errors.append(f"{n['qator']}: telefon yo'li «Fayllar»da: {p}")
                continue
            r = glob_re(p)
            if not any(r.match(f) for f in files):
                errors.append(f"{n['qator']}: fayl topilmadi: {n['id']} → {p}")
    loose = [f for f in files if not m.node(f)]
    for e in errors:
        print("XATO " + e)
    print(f"tugunlar: {len(nodes)}; fayllar: {len(files)}; "
          f"shoxi yo'q fayllar: {len(loose)}")
    if loose:
        top = {}
        for f in loose:
            d = "/".join(f.split("/")[:2]) if "/" in f else f
            top[d] = top.get(d, 0) + 1
        for d, c in sorted(top.items(), key=lambda x: -x[1])[:25]:
            print(f"  {c:4}  {d}")
    if a.telefon:
        print("\ntelefondagi yo'llar:")
        for nid in order:
            for p in nodes[nid]["telefonda_l"]:
                if not p.startswith(("/", "~")):
                    continue
                p = os.path.expanduser(p)
                if "*" in p:
                    import glob
                    ok = "bor" if glob.glob(p) else "YO'Q"
                else:
                    try:
                        ok = "bor" if os.path.lexists(p) else "YO'Q"
                    except PermissionError:
                        ok = "?"
                    if ok == "YO'Q" and not os.access(os.path.dirname(p) or "/", os.X_OK):
                        ok = "? (root)"
                if ok != "bor":
                    print(f"  {ok:8} {p}  [{nid}]")
    sys.exit(1 if errors else 0)


def resolve(nodes, q):
    if q in nodes:
        return q
    hits = [i for i in nodes if i.endswith("." + q) or i.split(".")[-1] == q]
    if len(hits) == 1:
        return hits[0]
    hits = hits or [i for i in nodes if q.lower() in i or q.lower() in nodes[i]["nom"].lower()]
    if len(hits) == 1:
        return hits[0]
    sys.exit(f"'{q}': " + ("bir nechta: " + ", ".join(hits) if hits else "topilmadi"))


def cmd_html(a):
    nodes, order, errors = load_tree()
    ev = all_events(nodes)
    per = {}
    for e in ev:
        per.setdefault(e["node"], []).append(e)
    data = []
    for nid in order:
        n = nodes[nid]
        own = per.get(nid, [])
        data.append({k: n.get(k) for k in (
            "id", "nom", "turi", "daraja", "ota", "bolalar", "xavf_k", "kirish",
            "holat", "nima", "nega", "ehtiyot", "matn", "fayllar_l",
            "telefonda_l", "boglik_l")} | {
            "soni": sum(len(v) for k, v in per.items() if under(nodes, nid, k)),
            "tarix": own[:12], "tarix_soni": len(own)})
    head = git("log", "-1", "--format=%h %as").strip()
    payload = json.dumps({"nodes": data, "head": head,
                          "yaratildi": dt.datetime.now().strftime("%Y-%m-%d %H:%M")},
                         ensure_ascii=False)
    tpl_path = os.path.join(ROOT, "docs/daraxt/daraxt.tpl.html")
    with open(tpl_path, encoding="utf-8") as f:
        tpl = f.read()
    with open(TREE, encoding="utf-8") as f:
        name = next((l[2:].strip() for l in f if l.startswith("# ")), "Daraxt")
    page = tpl.replace("{{NOM}}", name).replace("/*DATA*/null", payload.replace("</", "<\\/"))
    if not a.fragment:  # a full document, to open straight in a browser
        page = ('<!doctype html>\n<html lang="uz">\n<head>\n<meta charset="utf-8">\n'
                '<meta name="viewport" content="width=device-width, initial-scale=1, '
                'viewport-fit=cover">\n</head>\n<body>\n' + page + '\n</body>\n</html>\n')
    out = a.out or HTML
    with open(out, "w", encoding="utf-8") as f:
        f.write(page)
    print(f"yozildi: {out} ({len(data)} tugun, {len(ev)} voqea)")


def main():
    p = argparse.ArgumentParser(description="omonullOS daraxti")
    s = p.add_subparsers(dest="cmd", required=True)
    s.add_parser("daraxt").set_defaults(f=cmd_daraxt)
    k = s.add_parser("korsat"); k.add_argument("id"); k.add_argument("-n", type=int, default=10)
    k.set_defaults(f=cmd_korsat)
    q = s.add_parser("qayer"); q.add_argument("paths", nargs="+"); q.set_defaults(f=cmd_qayer)
    t = s.add_parser("tarix"); t.add_argument("id", nargs="?"); t.add_argument("-n", type=int, default=20)
    t.set_defaults(f=cmd_tarix)
    d = s.add_parser("qayd"); d.add_argument("id"); d.add_argument("nima")
    d.add_argument("--sabab", required=True); d.add_argument("--kim", default="Claude (telefon)")
    d.add_argument("--sana"); d.set_defaults(f=cmd_qayd)
    c = s.add_parser("tekshir"); c.add_argument("--telefon", action="store_true")
    c.set_defaults(f=cmd_tekshir)
    h = s.add_parser("html"); h.add_argument("out", nargs="?")
    h.add_argument("--fragment", action="store_true", help="no <html>/<head> (for publishing)")
    h.set_defaults(f=cmd_html)
    a = p.parse_args()
    a.f(a)


if __name__ == "__main__":
    main()
