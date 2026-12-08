#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Compares the phases of bb10-camera-finder.sh runs and names what follows BB10's torch and
each camera's viewfinder. Host side, Python 3 standard library only.

  python3 -I tools/camera-probe/camera-finder-diff.py FILE [FILE ...] [--json out.json]

Each file is the saved output of the run stage or of one or more sample stages. Samples are
grouped by the label at the start of their lines, not by file. The phases it knows: quiet
(required), torch-on, torch-off, rear, front, closed. Any other label is compared with quiet.

Every field of every item (a TLMM pin, a PM GPIO, an MPP, a regulator, a flash current sink, a
clock, a clock gate, an RPM status word, an RPM request word) is judged on its own:
  follows        one value in every sample of the base phase, one value in every sample of the
                 compared phase, and the two differ:
                   torch   quiet against torch-on; torch-off shows back to quiet, stays or mixed
                   rear    quiet against rear; closed shows
                   front   quiet against front; closed shows
                   <label> quiet against any other label
  noisy          more than one value within one phase; flagged as noise when that phase is
                 quiet, and not judged in a phase where it varies
Then the items that follow either viewfinder are set side by side (rear only, front only, both)
and grouped by role, and the candidates for the torch control are drawn from the torch list.

Exit: 0 it ran, 1 the JSON file could not be written, 2 usage or input it does not recognise.
"""

import argparse
import json
import re
import sys
from collections import Counter, OrderedDict

KINDS = OrderedDict([("tlmm", "gpio"), ("pmgpio", "gpio"), ("mpp", "mpp"), ("reg", "name"), ("led", "name"),
                     ("clk", "name"), ("gate", "name"), ("rpm", "word"), ("rpmreq", "resource")])
META = ("note", "prompt", "log", "VERDICT", "FAIL", "check", "lastlog")
PHASES = ("quiet", "torch-on", "torch-off", "rear", "front", "closed")
CONTRASTS = (("torch", "torch-on", "torch-off"), ("rear", "rear", "closed"), ("front", "front", "closed"))
SAMPLE_RE = re.compile(r"^sample=(\d+)/(\d+)$")
FIELD_RE = re.compile(r"^([a-z0-9_]+)=(\S*)$")
LABEL_RE = re.compile(r"^[a-z0-9-]+$")
ABSENT = "-"
ROLES = OrderedDict([("rails", ("reg", "rpmreq")), ("pins", ("tlmm",)), ("clocks", ("clk",)),
                     ("gates and power", ("gate",)), ("PMIC GPIO and MPP", ("pmgpio", "mpp")),
                     ("RPM status", ("rpm",)), ("flash current sinks", ("led",))])


class InputError(Exception):
    pass


def shorten(text, n=100):
    return text if len(text) <= n else text[:n] + "..."


def parse(path, phases, verified, warnings):
    """Adds the samples of one saved output to phases (label -> list of samples); a sample maps
    an item key (kind, id) to an ordered {field: value}. Returns {label: samples added}."""
    try:
        fh = open(path, encoding="utf-8", errors="replace")
    except OSError as e:
        raise InputError("%s: cannot read: %s" % (path, e.strerror or e))
    added = OrderedDict()
    current, current_tag = None, None
    with fh:
        for no, line in enumerate(fh, 1):
            text = line.rstrip("\r\n")
            tok = text.split()
            if not tok:
                continue
            where = "%s:%d" % (path, no)
            if tok[0] != "CAMFIND" or len(tok) < 2:
                raise InputError("%s: not a line of bb10-camera-finder.sh: %s" % (where, shorten(text)))
            if tok[1] in META:
                rest = " ".join(tok[2:])
                if tok[1] == "VERDICT" and rest == "sample ok" and current_tag:
                    verified.add(current_tag[0])
                elif tok[1] == "VERDICT" and rest.startswith(("sample stopped", "run stopped")):
                    warnings.append("%s: VERDICT %s" % (where, shorten(rest)))
                elif tok[1] == "FAIL":
                    warnings.append("%s: FAIL %s" % (where, shorten(rest)))
                continue
            if len(tok) < 4 or not LABEL_RE.match(tok[1]) or not SAMPLE_RE.match(tok[2]):
                raise InputError("%s: not a line of bb10-camera-finder.sh: %s" % (where, shorten(text)))
            label, tag, kind = tok[1], tok[2], tok[3]
            if kind in ("raw", "FAIL"):
                if kind == "FAIL":
                    warnings.append("%s: %s %s failed: %s" % (where, label, tag, shorten(" ".join(tok[4:]))))
                continue
            if kind not in KINDS:
                raise InputError("%s: unknown item kind '%s' (known: %s)" % (where, kind, ", ".join(KINDS)))
            fields = OrderedDict()
            for t in tok[4:]:
                m = FIELD_RE.match(t)
                if not m:
                    raise InputError("%s: '%s' is not key=value in: %s" % (where, shorten(t, 40), shorten(text)))
                fields[m.group(1)] = m.group(2)
            ident = KINDS[kind]
            if ident not in fields:
                raise InputError("%s: %s item without %s=: %s" % (where, kind, ident, shorten(text)))
            key = (kind, fields.pop(ident))
            # A new sample starts with a new label or sample= token, or when an item comes round
            # again (two runs of one sample each, saved into one file).
            if current is None or (label, tag) != current_tag or key in current:
                current = OrderedDict()
                phases.setdefault(label, []).append(current)
                added[label] = added.get(label, 0) + 1
                current_tag = (label, tag)
            current[key] = fields
    return added


def item_name(key, fields):
    kind, ident = key
    name = "%s %s=%s" % (kind, KINDS[kind], ident)
    if kind in ("rpm", "rpmreq") and fields.get("name"):
        name += " name=" + fields["name"]
    return name


def sort_key(key, order):
    kind, ident = key
    return (list(KINDS).index(kind), int(ident) if ident.isdigit() else 10 ** 6 + order[key])


def one(values):
    """The single value of a list, or None when it is empty or holds more than one value."""
    return values[0] if values and len(set(values)) == 1 else None


def after_of(values, base, test):
    if values is None:
        return "not sampled"
    if not values:
        return "not seen"
    if all(v == base for v in values):
        return "back to quiet"
    if all(v == test for v in values):
        return "stays"
    return "mixed"


def counts(values):
    c = Counter(values)
    return OrderedDict((v, c[v]) for v in sorted(c, key=lambda v: (-c[v], v)))


def state(table, phase):
    return " ".join("%s=%s" % (f, one(table[f].get(phase, [])) or "?") for f in table)


def build(phases):
    """Per item: {field: {phase: [values]}} over every phase that saw the item."""
    order = OrderedDict()
    for label in phases:
        for sample in phases[label]:
            for key in sample:
                order.setdefault(key, len(order))
    items = OrderedDict()
    for key in sorted(order, key=lambda k: sort_key(k, order)):
        obs = OrderedDict((label, [s[key] for s in phases[label] if key in s]) for label in phases)
        names = []
        for label in obs:
            for o in obs[label]:
                for f in o:
                    if f not in names:
                        names.append(f)
        table = OrderedDict((f, OrderedDict((label, [o.get(f, ABSENT) for o in obs[label]])
                                            for label in obs if obs[label])) for f in names)
        last = None
        for label in obs:
            if obs[label]:
                last = obs[label][-1]
        items[key] = (item_name(key, last), table)
    return items


def contrast(items, name, test, after):
    follows, unseen = [], []
    for key, (iname, table) in items.items():
        moved, unsteady = [], []
        seen_base = seen_test = False
        for f, per in table.items():
            b, t = per.get("quiet", []), per.get(test, [])
            seen_base, seen_test = seen_base or bool(b), seen_test or bool(t)
            if not b or not t:
                continue
            if one(b) is None or one(t) is None:
                unsteady.append(f)
            elif one(b) != one(t):
                a = per.get(after, []) if after else None
                moved.append(OrderedDict([("field", f), ("quiet", one(b)), (test, one(t)),
                                          ("after", after_of(a, one(b), one(t)))]))
        if not (seen_base and seen_test):
            unseen.append(iname)
            continue
        if moved:
            fs = [m["field"] for m in moved]
            rows = list(zip(*[table[f].get(after, []) for f in fs])) if after else None
            summary = after_of(rows, tuple(m["quiet"] for m in moved), tuple(m[test] for m in moved))
            follows.append(OrderedDict([("item", iname), ("kind", key[0]), ("id", key[1]), ("fields", moved),
                                        ("after", summary), ("also_unsteady", unsteady),
                                        ("state", state(table, test))]))
    return OrderedDict([("name", name), ("base", "quiet"), ("test", test), ("after", after),
                        ("follows", follows), ("not_seen", unseen)])


def side_by_side(items, rear, front):
    """Every item that follows either viewfinder, with the moved fields in each phase."""
    keys = OrderedDict()
    for c in (rear, front):
        if c:
            for e in c["follows"]:
                keys[(e["kind"], e["id"])] = e["item"]
    rows = []
    for key in items:
        if key not in keys:
            continue
        iname, table = items[key]
        fields, tags = [], []
        moved = set()
        for c in (rear, front):
            if c:
                for e in c["follows"]:
                    if (e["kind"], e["id"]) == key:
                        moved.update(m["field"] for m in e["fields"])
        for f in table:
            if f not in moved:
                continue
            v = OrderedDict((p, one(table[f].get(p, [])) if table[f].get(p) else None)
                            for p in ("quiet", "rear", "front", "closed"))
            q, r, fr = v["quiet"], v["rear"], v["front"]
            if not front:
                tag = "rear, front not sampled"
            elif not rear:
                tag = "front, rear not sampled"
            elif None in (q, r, fr):
                tag = "unclear"
            elif r != q and fr == q:
                tag = "rear only"
            elif fr != q and r == q:
                tag = "front only"
            elif r == fr:
                tag = "both"
            else:
                tag = "both, different values"
            tags.append(tag)
            fields.append(OrderedDict([("field", f)] + list(v.items()) + [("tag", tag)]))
        tag = tags[0] if tags and len(set(tags)) == 1 else "mixed"
        rows.append(OrderedDict([("item", iname), ("kind", key[0]), ("id", key[1]), ("tag", tag), ("fields", fields)]))
    return rows


def noise(items):
    out = []
    for key, (iname, table) in items.items():
        fields, in_quiet = [], False
        for f, per in table.items():
            varied = [p for p in per if one(per[p]) is None and per[p]]
            if varied:
                in_quiet = in_quiet or "quiet" in varied
                fields.append(OrderedDict([("field", f), ("varies_in", varied)]
                                          + [(p, counts(per[p])) for p in per]))
        if fields:
            out.append(OrderedDict([("item", iname), ("kind", key[0]), ("id", key[1]), ("in_quiet", in_quiet),
                                    ("fields", fields)]))
    return out


def field_of(entry, name):
    for m in entry["fields"]:
        if m["field"] == name:
            return m
    return None


def cand(entry, why):
    return OrderedDict([("item", entry["item"]), ("why", why), ("after", entry["after"])])


def torch_candidates(torch, items, phases):
    c = OrderedDict([("tlmm", []), ("tlmm_function", []), ("flash_sink", []), ("pmgpio_bank1", []),
                     ("pmgpio_bank_follows", []), ("mpp", []), ("regulator_enable", []), ("rpm", []),
                     ("camera_i2c", []), ("pmgpio_never_bank1", [])])
    if torch:
        for e in torch["follows"]:
            table = items[(e["kind"], e["id"])][1]

            def const(field, phase):
                return one(table.get(field, {}).get(phase, []))
            moves = ", ".join("%s %s to %s" % (m["field"], m["quiet"], m["torch-on"]) for m in e["fields"])
            if e["kind"] == "tlmm":
                func = field_of(e, "func")
                out, oe = field_of(e, "out"), field_of(e, "oe")
                if func:
                    c["tlmm_function"].append(cand(e, "function %s to %s" % (func["quiet"], func["torch-on"])))
                elif const("func", "quiet") == "0" and const("oe", "torch-on") == "1" and (out or oe):
                    c["tlmm"].append(cand(e, "GPIO function 0, driven while on: " + moves))
            elif e["kind"] == "led":
                level = const("level", "torch-on")
                c["flash_sink"].append(cand(e, moves + (" (level %s = %d mA while on)" % (level, 20 * int(level))
                                                        if level and level.isdigit() else "")))
            elif e["kind"] == "pmgpio":
                bank, value = field_of(e, "bank"), field_of(e, "value")
                if not bank and value and const("bank", "quiet") == "1":
                    c["pmgpio_bank1"].append(cand(e, "bank 1 in both, value %s to %s" % (value["quiet"], value["torch-on"])))
                elif bank:
                    c["pmgpio_bank_follows"].append(cand(e, "register shows bank %s, then %s: the pin was written"
                                                         % (bank["quiet"], bank["torch-on"])))
            elif e["kind"] == "mpp":
                c["mpp"].append(cand(e, moves))
            elif e["kind"] == "reg":
                en = [m for m in e["fields"] if m["field"] == "enable"]
                if en:
                    c["regulator_enable"].append(cand(e, moves))
            elif e["kind"] in ("rpm", "rpmreq"):
                c["rpm"].append(cand(e, moves))
            elif e["kind"] in ("clk", "gate") and e["id"].startswith("gsbi4"):
                c["camera_i2c"].append(cand(e, moves))
    seen_bank1, pins = set(), set()
    for label in phases:
        for s in phases[label]:
            for (kind, ident), fields in s.items():
                if kind == "pmgpio":
                    pins.add(ident)
                    if fields.get("bank") == "1":
                        seen_bank1.add(ident)
    c["pmgpio_never_bank1"] = sorted((int(p) if p.isdigit() else p for p in pins - seen_bank1),
                                     key=lambda p: (isinstance(p, str), p))
    return c


def ranges(numbers):
    nums = [n for n in numbers if isinstance(n, int)]
    out, i = [], 0
    while i < len(nums):
        j = i
        while j + 1 < len(nums) and nums[j + 1] == nums[j] + 1:
            j += 1
        out.append(str(nums[i]) if i == j else "%d-%d" % (nums[i], nums[j]))
        i = j + 1
    return ", ".join(out + [str(n) for n in numbers if not isinstance(n, int)])


def fmt_counts(c):
    return ", ".join("%s (%d)" % (v, n) for v, n in c.items()) or "not seen"


def report(result):
    w = sys.stdout.write
    for f in result["inputs"]:
        w("%s: %s\n" % (f["file"], ", ".join("%s %d" % (k, v) for k, v in f["labels"].items()) or "no sample"))
    w("phases: %s\n" % (", ".join("%s %d samples" % (k, v) for k, v in result["phases"].items())))
    for msg in result["warnings"]:
        w("warning: %s\n" % msg)
    titles = {"torch": "(a) follows the torch: quiet against torch-on; torch-off shows",
              "rear": "(b) follows the rear viewfinder: quiet against rear; closed shows",
              "front": "(c) follows the front viewfinder: quiet against front; closed shows"}
    for c in result["contrasts"]:
        if c["name"] not in titles and c is result["contrasts"][3]:
            w("\n(d) other phases against quiet\n")
        title = titles.get(c["name"], "  %s: quiet against %s" % (c["name"], c["test"]))
        if c.get("missing"):
            w("\n%s: %s not sampled\n" % (title, c["test"]))
            continue
        w("\n%s: %d\n" % (title, len(c["follows"])))
        for e in c["follows"]:
            moves = "; ".join("%s %s to %s" % (m["field"], m["quiet"], m[c["test"]]) for m in e["fields"])
            w("  %-30s %s | %s: %s\n" % (e["item"], moves, c["after"] or "after", e["after"]))
            w("  %-30s in %s: %s\n" % ("", c["test"], e["state"]))
            if e["also_unsteady"]:
                w("  %-30s also varies: %s\n" % ("", ", ".join(e["also_unsteady"])))
        if not c["follows"]:
            w("  none\n")
    w("\n(e) the two viewfinders side by side, by role (field quiet/rear/front/closed)\n")
    rows = result["cameras"]
    for role, kinds in ROLES.items():
        mine = [r for r in rows if r["kind"] in kinds]
        if not mine:
            continue
        w("  %s:\n" % role)
        for r in mine:
            vals = "; ".join("%s %s/%s/%s/%s" % (f["field"], f["quiet"], f["rear"], f["front"], f["closed"])
                             for f in r["fields"])
            w("    %-30s %-22s %s\n" % (r["item"], r["tag"], vals))
    if not rows:
        w("  none\n")
    n = result["noisy"]
    w("\n(f) noisy: more than one value within a phase, not judged there: %d\n" % len(n))
    for e in n:
        for v in e["fields"]:
            per = "; ".join("%s %s" % (p, fmt_counts(v[p])) for p in v if p not in ("field", "varies_in"))
            flag = "NOISE IN QUIET " if "quiet" in v["varies_in"] else ""
            w("  %-30s %s%s: %s\n" % (e["item"], flag, v["field"], per))
    if not n:
        w("  none\n")
    c = result["torch_candidates"]
    w("\n(g) candidates for the torch control\n")
    sections = [("tlmm", "TLMM pin in GPIO function 0, driven while on, out or output enable follows the torch"),
                ("tlmm_function", "TLMM pin whose function follows the torch"),
                ("flash_sink", "PM8922 flash current sink that follows the torch"),
                ("pmgpio_bank1", "PM GPIO whose register shows bank 1, value follows the torch"),
                ("pmgpio_bank_follows", "PM GPIO whose register shows another bank with the torch on"),
                ("mpp", "MPP that follows the torch"),
                ("regulator_enable", "regulator enable that follows the torch"),
                ("rpm", "RPM status or request word that follows the torch"),
                ("camera_i2c", "GSBI4 (camera I2C) clock that follows the torch: the flash driver may be an I2C chip")]
    for k, title in sections:
        w("  %s:\n" % title)
        for e in c[k]:
            w("    %-28s %s | torch-off: %s\n" % (e["item"], e["why"], e["after"]))
        if not c[k]:
            w("    none\n")
    w("  PM GPIO never shown in bank 1 in any sample (its level cannot be seen read-only): %s\n"
      % (ranges(c["pmgpio_never_bank1"]) or "none"))


def main(argv):
    ap = argparse.ArgumentParser(prog="camera-finder-diff.py",
                                 description="Compare the phases of bb10-camera-finder.sh runs.")
    ap.add_argument("files", nargs="+", metavar="FILE", help="saved runs, any number")
    ap.add_argument("--json", metavar="FILE", help="also write the result as JSON to FILE")
    args = ap.parse_args(argv)
    phases, verified, warnings, inputs = OrderedDict(), set(), [], []
    try:
        for path in args.files:
            added = parse(path, phases, verified, warnings)
            inputs.append(OrderedDict([("file", path), ("labels", added)]))
        if "quiet" not in phases:
            raise InputError("no quiet sample in %s: the quiet phase is the base of every comparison"
                             % ", ".join(args.files))
    except InputError as e:
        sys.stderr.write("camera-finder-diff: %s\n" % e)
        return 2
    ordered = OrderedDict((p, phases[p]) for p in PHASES if p in phases)
    ordered.update((p, phases[p]) for p in phases if p not in ordered)
    for label, samples in ordered.items():
        if label not in verified:
            warnings.append("%s: no 'CAMFIND VERDICT sample ok' after its samples: the run may have been cut short"
                            % label)
        if len(samples) < 3:
            warnings.append("%s: %d sample(s): with fewer than 3, noise cannot be told from a change"
                            % (label, len(samples)))
    items = build(ordered)
    contrasts = []
    for name, test, after in CONTRASTS:
        if test in ordered:
            contrasts.append(contrast(items, name, test, after if after in ordered else None))
        else:
            contrasts.append(OrderedDict([("name", name), ("base", "quiet"), ("test", test), ("after", after),
                                          ("missing", True), ("follows", []), ("not_seen", [])]))
    for label in ordered:
        if label not in PHASES:
            contrasts.append(contrast(items, label, label, None))
    by_name = OrderedDict((c["name"], c) for c in contrasts[:3])
    rear = by_name["rear"] if not by_name["rear"].get("missing") else None
    front = by_name["front"] if not by_name["front"].get("missing") else None
    torch = by_name["torch"] if not by_name["torch"].get("missing") else None
    result = OrderedDict([("inputs", inputs),
                          ("phases", OrderedDict((p, len(s)) for p, s in ordered.items())),
                          ("warnings", warnings), ("contrasts", contrasts),
                          ("cameras", side_by_side(items, rear, front)),
                          ("noisy", noise(items)),
                          ("torch_candidates", torch_candidates(torch, items, ordered))])
    report(result)
    if args.json:
        try:
            with open(args.json, "w", encoding="utf-8") as fh:
                json.dump(result, fh, indent=1)
                fh.write("\n")
        except OSError as e:
            sys.stderr.write("camera-finder-diff: cannot write %s: %s\n" % (args.json, e.strerror or e))
            return 1
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except BrokenPipeError:
        sys.stderr.close()
        sys.exit(0)
