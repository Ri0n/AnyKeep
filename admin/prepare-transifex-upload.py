#!/usr/bin/env python3
"""Prepare and verify isolated, non-destructive Transifex translation deltas."""
import argparse
from collections import Counter
import configparser
from copy import deepcopy
import json
from pathlib import Path
import runpy
import shlex
import shutil
import xml.etree.ElementTree as ET

M = runpy.run_path(str(Path(__file__).with_name("merge-transifex.py")))
ROOT = M["ROOT"]
read, state, values = M["read_catalog"], M["state"], M["values"]
historical, translated = M["HISTORICAL"], M["translated"]
resources = M["RESOURCES"]
OTHER_FORMS = json.loads(Path(__file__).with_name("transifex-plural-other.json").read_text(encoding="utf-8"))


def catalog(path):
    root = ET.parse(path).getroot()
    if root.tag != "TS":
        raise ValueError(f"Not a TS catalog: {path}")
    return root, read(root)


def active(messages):
    return {k: v for k, v in messages.items() if state(v) not in historical}


def translation(messages, key):
    msg = messages.get(key)
    return msg.find("translation") if msg is not None else None


def safe_values(t, key):
    required = Counter(M["PLACEHOLDER"].findall(key[1]))
    return bool(values(t)) and all(
        text.strip() and Counter(M["PLACEHOLDER"].findall(text)) == required
        for form in values(t) for text in form
    )


def plural_for_upload(language, local, remote, source=None):
    """Use the server's exported shape; never invent a missing fractional form."""
    if remote is None:
        return None
    a, b = local.findall("numerusform"), remote.findall("numerusform")
    if not a or not b:
        return None
    if len(a) == len(b):
        return deepcopy(local)
    result = deepcopy(local)
    if language in {"ru", "uk", "pl"} and len(a) == 3 and len(b) == 4:
        # CLDR one/few/many cover Qt's integer forms; retain the server's other.
        if M["qt_text"](b[3]).strip():
            result.append(deepcopy(b[3]))
        else:
            # Explicitly translated fractional forms, not a generic plural guess.
            other = OTHER_FORMS.get(language, {}).get(source)
            if not other:
                return None
            ET.SubElement(result, "numerusform").text = other
        return result
    if language == "tr" and len(a) == 1 and len(b) == 2:
        # Turkish uses the same noun form with all numeric quantities.
        result.append(deepcopy(a[0]))
        return result
    return None


def delta(local_root, source, remote, language, plurals=False):
    """Add only missing translations; report all divergent existing values."""
    result = deepcopy(local_root)
    decisions = []
    keep = set()
    for key, msg in read(result).items():
        t = msg.find("translation")
        if state(msg) != "finished" or not translated(t) or (plurals and not key[-1]):
            continue
        rt = translation(remote, key)
        a, b = values(t), values(rt)
        if a == b:
            continue
        reason = None
        if key not in source:
            reason = "missing-source"
        elif not safe_values(t, key):
            reason = "incomplete-or-placeholder-mismatch"
        elif key[-1]:
            adapted = plural_for_upload(language, t, rt, key[1])
            if adapted is not None and values(adapted) == b:
                continue
            if not plurals:
                reason = "plural-deferred"
            elif adapted is None or not safe_values(adapted, key):
                reason = "plural-shape-needs-review"
            elif translated(rt):
                reason = "conflict"
            else:
                msg.remove(t)
                msg.append(adapted)
        elif translated(rt):
            reason = "conflict"
        if reason:
            decisions.append({"key": key, "reason": reason, "local": a, "remote": b})
        else:
            keep.add(msg)
    for ctx in [result, *result.findall("context")]:
        for msg in ctx.findall("message"):
            if msg not in keep:
                ctx.remove(msg)
    for ctx in result.findall("context"):
        if not ctx.findall("message"):
            result.remove(ctx)
    return result, decisions


def write_ts(path, root):
    path.write_text('<?xml version="1.0" encoding="utf-8"?>\n<!DOCTYPE TS>\n'
                    + ET.tostring(root, encoding="unicode") + "\n", encoding="utf-8")


def files(directory, resource):
    return {p.name: p for p in directory.glob(resource + "_*.ts")
            if p.name != resource + "_en.ts"}


def prepare(snapshot, output, new_languages, plurals, languages):
    if M["git"]("status", "--porcelain", "--", ".tx", "translations").strip():
        raise ValueError("Commit translation and configuration changes before preparation")
    snapshot = snapshot.resolve() / "translations"
    output = output.resolve()
    if output.is_relative_to(ROOT):
        raise ValueError("Output must be a new directory outside the checkout")
    if output.exists():
        raise ValueError("Output must not already exist")
    config = configparser.ConfigParser(interpolation=None)
    config.read(ROOT / ".tx/config")
    plans, report = {}, {}
    for resource in resources:
        local_dir = ROOT / "translations"
        _, source = catalog(snapshot / (resource + "_en.ts"))
        _, local_source = catalog(local_dir / (resource + "_en.ts"))
        source = active(source)
        if set(active(local_source)) != set(source):
            raise ValueError(f"{resource}: source keys differ; reconcile sources before upload")
        local, remote = files(local_dir, resource), files(snapshot, resource)
        if not remote:
            raise ValueError(f"{resource}: missing target snapshot")
        for name, path in sorted(local.items()):
            language = name[len(resource) + 1:-3]
            if languages and language not in languages:
                continue
            if name not in remote and language not in new_languages:
                raise ValueError(f"{name}: missing snapshot; explicitly approve a new language")
            root, _ = catalog(path)
            remote_messages = active(catalog(remote[name])[1]) if name in remote else {}
            result, decisions = delta(root, source, remote_messages, language, plurals)
            count = len(read(result))
            report[name] = {"upload": count, "deferred": decisions}
            if count:
                plans[name] = result
    output.mkdir(mode=0o700)
    (output / ".tx").mkdir()
    (output / "translations").mkdir()
    shutil.copy2(ROOT / ".tx/config", output / ".tx/config")
    for name, root in plans.items():
        write_ts(output / "translations" / name, root)
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n",
                                       encoding="utf-8")
    for name, entry in report.items():
        print(f"{name}: upload={entry['upload']}, deferred={dict(Counter(d['reason'] for d in entry['deferred']))}")
    # Explicit resource/language combinations avoid CLI --all touching other catalogs.
    for resource in resources:
        resource_id, = [s for s in config.sections()
                        if config[s].get("source_file") == f"translations/{resource}_en.ts"]
        langs = sorted(name[len(resource) + 1:-3] for name in plans
                       if name.startswith(resource + "_"))
        if langs:
            print(f"(cd {shlex.quote(str(output))} && tx push -t -l {','.join(langs)} --silent {shlex.quote(resource_id)})")


def verify_values(before, sent, after):
    lost = before.keys() - after.keys()
    unexpected = {k for k in before.keys() & after.keys()
                  if before[k] != after[k] and sent.get(k) != after[k]}
    unconfirmed = {k for k, v in sent.items() if after.get(k) != v}
    return {"lost": sorted(lost), "unexpected": sorted(unexpected),
            "unconfirmed": sorted(unconfirmed)}


def nonempty(path):
    if not path.exists():
        return {}
    return {k: values(v.find("translation")) for k, v in active(catalog(path)[1]).items()
            if translated(v.find("translation"))}


def verify(before, upload, after):
    before, upload, after = (p / "translations" for p in (before, upload, after))
    failed = False
    for resource in resources:
        source_name = resource + "_en.ts"
        if set(active(catalog(before / source_name)[1])) != set(active(catalog(after / source_name)[1])):
            raise ValueError(f"{resource}: sources changed during upload")
        names = set().union(*(files(d, resource) for d in (before, upload, after)))
        for name in sorted(names):
            a, b, c = (nonempty(d / name) for d in (before, upload, after))
            issues = verify_values(a, b, c)
            print(f"{name}: {len(a)} -> {len(c)}, " + ", ".join(f"{k}={len(v)}" for k, v in issues.items()))
            for kind, keys in issues.items():
                for key in keys:
                    print(f"  {kind}: {key!r}")
            failed |= any(issues.values()) or not (after / name).exists()
    return int(failed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("prepare")
    p.add_argument("snapshot", type=Path)
    p.add_argument("output", type=Path)
    p.add_argument("--new-language", action="append", default=[])
    p.add_argument("--language", action="append", default=[], help="Limit preparation to this language (repeatable)")
    p.add_argument("--plurals", action="store_true", help="Experimental: only compatible missing plurals")
    v = commands.add_parser("verify")
    for name in ("before", "upload", "after"):
        v.add_argument(name, type=Path)
    args = parser.parse_args()
    if args.command == "prepare":
        prepare(args.snapshot, args.output, args.new_language, args.plurals, args.language)
        return 0
    return verify(args.before, args.upload, args.after)


if __name__ == "__main__":
    raise SystemExit(main())
