#!/usr/bin/env python3
"""Stage and audit an AnyKeep Qt translation merge from a local Transifex export."""

import argparse
from collections import Counter
from copy import deepcopy
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
RESOURCES = ("anykeep", "plugin_metadata")
HISTORICAL = {"obsolete", "vanished"}
PLACEHOLDER = re.compile(r"%L?(?:n|[1-9][0-9]?)")


def git(*args):
    return subprocess.check_output(["git", "-C", ROOT, *args])


def qt_tool(name):
    return (os.environ.get(name.upper()) or shutil.which(name, path="/usr/lib/qt6/bin")
            or shutil.which(name + "6") or name)


def qt_text(element):
    if element is None:
        return ""
    text = element.text or ""
    for child in element:
        if child.tag != "byte":
            raise ValueError(f"Unexpected child in Qt text: {child.tag}")
        value = child.attrib["value"]
        text += chr(int(value[1:], 16) if value.startswith("x") else int(value))
        text += child.tail or ""
    return text


def read_catalog(root):
    messages = {}
    for context in [root, *root.findall("context")]:
        for message in context.findall("message"):
            key = (qt_text(context.find("name")), qt_text(message.find("source")),
                   qt_text(message.find("comment")), message.get("id", ""),
                   message.get("numerus") == "yes")
            if key in messages:
                raise ValueError(f"Duplicate TS message: {key}")
            messages[key] = message
    return messages


def state(message):
    translation = message.find("translation")
    return translation.get("type", "finished") if translation is not None else "unfinished"


def forms(translation):
    return translation.findall("numerusform") or [translation]


def values(translation):
    if translation is None:
        return ()
    return tuple(tuple(qt_text(variant) for variant in form.findall("lengthvariant") or [form])
                 for form in forms(translation))


def translated(translation):
    return any(text for form in values(translation) for text in form)


def translations(messages):
    return {key: message.find("translation") for key, message in messages.items()
            if translated(message.find("translation"))}


def stats(messages):
    statuses = Counter(map(state, messages.values()))
    return dict(messages=len(messages), nonempty=len(translations(messages)),
                **{status: statuses[status] for status in ("unfinished", "obsolete", "vanished")})


def append_message(root, key, message):
    if key[0]:
        for context in root.findall("context"):
            if qt_text(context.find("name")) == key[0]:
                context.append(message)
                return
        context = ET.SubElement(root, "context")
        ET.SubElement(context, "name").text = key[0]
        context.append(message)
    else:
        root.append(message)


def write_catalog(path, root, resource):
    # lupdate writes the application catalogs in Qt's own format afterwards.
    if resource == "plugin_metadata":
        ET.indent(root, space="    ")
    path.write_text('<?xml version="1.0" encoding="utf-8"?>\n<!DOCTYPE TS>\n'
                    + ET.tostring(root, encoding="unicode") + "\n", encoding="utf-8")


def choose(key, local, remote, branch_changed, language, plural_count, note):
    if remote is None:
        return local
    if key[-1] and len(forms(remote)) != plural_count:
        if language in {"ru", "uk", "pl"} and len(forms(remote)) == 4 and plural_count == 3:
            # Transifex exports CLDR one/few/many/other. Qt takes an integer %n.
            note["transifex_extra_plural"] = values(remote)[3:]
            remote = deepcopy(remote)
            remote.remove(forms(remote)[3])
        elif language == "tr" and len(forms(remote)) == 2 and plural_count == 1:
            # Qt uses a single integer form. Collapse only identical forms.
            if values(remote)[0] != values(remote)[1]:
                note["transifex_deferred"] = "Turkish CLDR forms differ"
                return local
            note["transifex_extra_plural"] = values(remote)[1:]
            remote = deepcopy(remote)
            remote.remove(forms(remote)[1])
        elif plural_count is not None:
            note["transifex_deferred"] = "Plural form count differs from Qt"
            return local
    required = set(PLACEHOLDER.findall(key[1]))
    if any(set(PLACEHOLDER.findall(text)) != required
           for form in values(remote) for text in form if text):
        note["transifex_deferred"] = "Placeholder mismatch"
        return local
    if key[-1] and remote.get("type") != "unfinished" and not all(
            translated(form) for form in forms(remote)):
        remote = deepcopy(remote)
        remote.set("type", "unfinished")
    if local is not None and values(local) == values(remote):
        # Do not downgrade finished local work to unfinished, or override an
        # explicit branch status change. Accept a finished server translation
        # when it confirms the same unfinished local text.
        if not branch_changed and local.get("type") == "unfinished" and remote.get("type") is None:
            return remote
        return local
    preferred, other = (local, remote) if branch_changed else (remote, local)
    if other is None or not key[-1] or len(forms(preferred)) != len(forms(other)):
        return preferred
    result = deepcopy(preferred)
    for index, (a, b) in enumerate(zip(forms(preferred), forms(other))):
        if not translated(a) and translated(b):
            slot = forms(result)[index]
            result.remove(slot)
            result.insert(index, deepcopy(b))
            if other.get("type") == "unfinished":
                result.set("type", "unfinished")
    if not all(translated(form) for form in forms(result)):
        result.set("type", "unfinished")
    return result


def merge_catalog(path, local_path, template, remote_path, remote_source, base, base_source, resource):
    exists = local_path.exists()
    remote_root = ET.parse(remote_path).getroot() if remote_path.exists() else ET.Element("TS")
    remote = read_catalog(remote_root)
    local_root = ET.parse(local_path).getroot() if exists else ET.Element(
        "TS", version="2.1", language=remote_root.attrib["language"])
    local = read_catalog(local_root)
    local_root = deepcopy(local_root)
    working = read_catalog(local_root)
    local_values, remote_values, base_values = map(translations, (local, remote, base))
    expected = {}
    decisions = {}
    plural_count = next((len(forms(m.find("translation"))) for k, m in local.items()
                         if k[-1] and m.find("translation") is not None
                         and state(m) not in HISTORICAL), None)
    ids = {key[3]: key for key in template if key[3]}
    for key in dict.fromkeys([*local, *template, *base_values, *remote]):
        a, b, previous = local_values.get(key), remote_values.get(key), base_values.get(key)
        note = {}
        original = remote_source.get(key)
        source_text = values(original.find("translation")) if original is not None else ()
        # A source upload can remove retired keys from the remote template.
        # Consult the pre-edit English catalog as well when identifying old
        # untranslated template text mistakenly stored in target catalogs.
        old_source = base_source.get(key)
        old_source_text = values(old_source.find("translation")) if old_source is not None else ()
        if (previous is not None and state(base[key]) == "obsolete"
                and values(previous) in (source_text, old_source_text)):
            note["git_base_template_text"] = values(previous)
            previous = None
        if b is not None and state(remote[key]) in HISTORICAL:
            if values(b) == source_text:
                note["transifex_deferred"] = "Historical text copied from the English template"
                b = None
            elif key in template:
                note["transifex_deferred"] = "Historical remote translation for an active key"
                b = None
        local_candidate = a if a is not None else previous
        if local_candidate is not None and b is not None and values(local_candidate) != values(b):
            note["conflict"] = True
        branch_changed = a is not None and (previous is None or values(a) != values(previous)
                                             or state(local[key]) != state(base[key]))
        selected = choose(key, local_candidate, b,
                          branch_changed, local_root.get("language"), plural_count, note)
        if key[3] and ids.get(key[3], key) != key and key not in template:
            if selected is not None:
                note["archive_only"] = "Message ID reused by a different source"
            if key in working:
                context = next((c for c in local_root.findall("context")
                                if qt_text(c.find("name")) == key[0]), local_root)
                context.remove(working[key])
            selected = None
        retire_metadata = (resource == "plugin_metadata" and key in local and key not in template
                           and state(local[key]) not in HISTORICAL)
        if selected is not None and (selected is not a or retire_metadata):
            message = working.get(key)
            if message is None:
                message = deepcopy(template.get(key) if key in template
                                   else base[key] if key in base else remote[key])
                if key not in template:
                    for location in message.findall("location"):
                        message.remove(location)
                append_message(local_root, key, message)
            old = message.find("translation")
            if old is not None:
                message.remove(old)
            translation = deepcopy(selected)
            if key not in template:
                translation.set("type", "vanished")
            elif translation.get("type") in HISTORICAL:
                translation.set("type", "unfinished")
            message.append(translation)
        elif retire_metadata:
            working[key].find("translation").set("type", "obsolete")
        if selected is not None:
            expected[key] = values(selected)
        if selected is not None and (a is None or values(a) != values(selected)):
            note["selected"] = "Git base" if selected is previous else (
                "Transifex" if selected is b or "transifex_extra_plural" in note else "merged")
            if key in template and a is None:
                note["restored"] = True
        if selected is not None and a is not None and values(a) == values(selected) and note:
            note["selected"] = "local"
        if note:
            for label, translation in (("local", a), ("transifex", remote_values.get(key)),
                                       ("git_base", previous), ("result", selected)):
                if translation is not None:
                    note[label] = values(translation)
            decisions[key] = note
    pending = read_catalog(local_root)
    if exists or translations(pending):
        for key, message in template.items():
            if key not in pending:
                blank = deepcopy(message)
                t = blank.find("translation")
                if t is not None:
                    blank.remove(t)
                ET.SubElement(blank, "translation", type="unfinished")
                append_message(local_root, key, blank)
        if not exists or ET.tostring(local_root) != ET.tostring(ET.parse(local_path).getroot()):
            write_catalog(path, local_root, resource)
    return local, remote, expected, decisions


def audit(path, template, local, remote, expected, decisions):
    final = read_catalog(ET.parse(path).getroot()) if path.exists() else {}
    active = {key for key, message in final.items() if state(message) not in HISTORICAL}
    if path.exists() and active != set(template):
        raise ValueError(f"{path.name}: {len(template.keys() - active)} missing and "
                         f"{len(active - template.keys())} unexpected active keys")
    final_values = translations(final)
    for key, selected in expected.items():
        if values(final_values.get(key)) != selected:
            raise ValueError(f"{path.name}: lupdate changed the selected translation for {key}")
    sources = {"local": local}
    if not path.stem.endswith("_en"):
        sources["transifex"] = remote
    for label, messages in sources.items():
        for key, original in translations(messages).items():
            original = values(original)
            if (values(final_values.get(key)) != original
                    and decisions.get(key, {}).get(label) != original):
                raise ValueError(f"{path.name}: {label} translation lost for {key}")
    return {
        "local": stats(local), "transifex": stats(remote), "final": stats(final),
        "final_active_nonempty": sum(key in active for key in final_values),
        "local_only": sorted(local.keys() - remote.keys()),
        "transifex_only": sorted(remote.keys() - local.keys()),
        "would_lose_on_pull": sorted(translations(local).keys() - translations(remote).keys()),
        "would_change_on_pull": sorted(key for key, original in translations(local).items()
                                       if key in remote and translated(remote[key].find("translation"))
                                       and values(original) != values(remote[key].find("translation"))),
        "inactive_translations": [{"key": key, "translation": values(final_values[key])}
                                  for key in sorted(final_values.keys() - active)],
        "decisions": [{"key": key, **note} for key, note in decisions.items()],
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path, help="tx pull directory with source and target TS files")
    parser.add_argument("output", type=Path, help="new directory outside the checkout")
    parser.add_argument("base", help="Git revision before local translation edits")
    args = parser.parse_args()
    snapshot, output = args.snapshot.resolve(), args.output.resolve()
    if output.is_relative_to(ROOT):
        parser.error("output must be outside the checkout")
    base = git("rev-parse", "--verify", args.base + "^{commit}").decode().strip()
    git("merge-base", "--is-ancestor", base, "HEAD")
    base_files = set(git("ls-tree", "-r", "--name-only", base, "translations").decode().splitlines())
    output.mkdir(mode=0o700)
    with tempfile.TemporaryDirectory(dir=output, prefix="sources-") as temporary:
        stage = Path(temporary)
        for directory in ("libanykeep", "plugins", "src", "translations"):
            shutil.copytree(ROOT / directory, stage / directory)
        (stage / "admin").mkdir()
        shutil.copy2(ROOT / "admin/update-translations.sh", stage / "admin")
        with (output / "lupdate.log").open("w") as log:
            subprocess.run([stage / "admin/update-translations.sh", "--keep-obsolete"],
                           stdout=log, stderr=subprocess.STDOUT, check=True)
        inputs = {}
        templates = {}
        for resource in RESOURCES:
            source_name = f"{resource}_en.ts"
            local_dir, remote_dir = stage / "translations", snapshot / "translations"
            source = read_catalog(ET.parse(local_dir / source_name).getroot())
            templates[resource] = {key: m for key, m in source.items() if state(m) not in HISTORICAL}
            remote_source = read_catalog(ET.parse(remote_dir / source_name).getroot())
            source_relative = f"translations/{source_name}"
            base_source = (read_catalog(ET.fromstring(git("show", f"{base}:{source_relative}")))
                           if source_relative in base_files else {})
            files = {p.name for directory in (local_dir, remote_dir)
                     for p in directory.glob(f"{resource}_*.ts")} - {source_name}
            if not any((remote_dir / name).exists() for name in files):
                raise ValueError(f"Missing Transifex translations for {resource}")
            for name in sorted(files):
                relative = f"translations/{name}"
                old = (read_catalog(ET.fromstring(git("show", f"{base}:{relative}")))
                       if relative in base_files else {})
                inputs[name] = (resource, merge_catalog(local_dir / name, ROOT / relative, templates[resource],
                                                       remote_dir / name, remote_source, old, base_source,
                                                       resource))
            original = read_catalog(ET.parse(ROOT / "translations" / source_name).getroot())
            inputs[source_name] = (resource, (original, remote_source, {}, {}))
        with (output / "lupdate.log").open("a") as log:
            subprocess.run([stage / "admin/update-translations.sh", "--keep-obsolete"],
                           stdout=log, stderr=subprocess.STDOUT, check=True)
        # The updated English catalog is the active source set discovered by lupdate.
        english = read_catalog(ET.parse(stage / "translations/anykeep_en.ts").getroot())
        templates["anykeep"] = {key: m for key, m in english.items() if state(m) not in HISTORICAL}
        report = {name: audit(stage / "translations" / name, templates[resource], *data)
                  for name, (resource, data) in inputs.items()}
        qm_dir = output / "qm"
        qm_dir.mkdir()
        with (output / "lrelease.log").open("w") as log:
            paths = sorted(stage.glob("translations/*.ts"))
            for path in paths:
                original = ROOT / path.relative_to(stage)
                if original.exists():
                    before = ET.parse(original).getroot()
                    after = ET.parse(path).getroot()
                    if ET.tostring(before) == ET.tostring(after):
                        shutil.copy2(original, path)
                subprocess.run([qt_tool("lrelease"), path, "-qm", qm_dir / path.with_suffix(".qm").name],
                               stdout=log, stderr=subprocess.STDOUT, check=True)
        target = output / "translations"
        target.mkdir()
        for path in paths:
            shutil.copy2(path, target)
    (output / "report.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n",
                                        encoding="utf-8")
    print(f"Staged {len(paths)} catalogs in {output}")


if __name__ == "__main__":
    main()
