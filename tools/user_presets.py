#!/usr/bin/env python3
"""Checks the presets that players share, see presets/README.md. Needs nothing but Python.

user_presets.py check                                    all files in presets/, for CI: is every option still there?
user_presets.py issue <event.json> <comment.md>          a sent in preset, writes the answer for the issue
user_presets.py issue <event.json> <comment.md> --add <commit.txt>   the same, and adds the file. Fails if it can't.

An issue is text from a stranger: nothing in it is run, used as a path or shown outside a code block, and only the letters
below get through. src/user_presets.cpp has the same rules for the layer."""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PRESETS = ROOT / "presets"
TEXT = re.compile(r"[A-Za-z0-9 .,:;!?'()&+/%-]*")
VALUE = re.compile(r"[A-Za-z0-9._() -]{1,32}")
FIELDS = {"Preset name": "name", "Game": "game", "What makes it unique?": "about", "Preset": "preset", "Permission": "permission",
          "Screenshots": "pictures"}
LONGEST = {"name": 40, "game": 80, "about": 240}


def effects_and_options():
    """Read from the source, so that there is no second list to keep up to date"""
    effects = re.findall(r'^            \{"([a-z0-9]+)",$', (ROOT / "src/effect_registry.cpp").read_text(), re.M)
    source = "".join(p.read_text() for p in sorted((ROOT / "src").glob("*.cpp")))
    options = set(re.findall(r'\.key\s*=\s*"(\w+)"', source))
    options |= set(re.findall(r'"(\w+PresetApplied)"', source)) | {"fxaaWithCrystalClear"}
    if len(effects) < 5 or len(options) < 50:
        sys.exit("Found hardly any effect or option in src/. Were they written in another way? Then fix this function.")
    return set(effects) - {"lut"}, options


EFFECTS, OPTIONS = effects_and_options()


def is_shareable(key):
    prefix = re.match(r"[a-z0-9]*", key).group()
    return key in OPTIONS and prefix in EFFECTS and "Debug" not in key


def check_settings(text):
    """Returns the lines to keep, what is wrong, and what was left out"""
    settings, errors, left_out = {}, [], []
    for line in text.splitlines()[:1000]:
        key, equals, value = (part.strip() for part in line.partition("="))
        if not equals or key.startswith("#"):
            continue
        value = value.strip('"')
        if key == "effects":
            names = value.split(":")
            unknown = [n for n in names if n not in EFFECTS]
            if unknown:
                errors.append("The effect chain has something that is not a built-in effect, or needs a file: " + shown(unknown))
            elif len(names) > 20 or len(set(names)) != len(names):
                errors.append("The effect chain is too long or has an effect twice")
            settings[key] = value
        elif not is_shareable(key):
            left_out.append(key)
        elif not VALUE.fullmatch(value):
            errors.append("Not a number or a name: the value of " + shown([key]))
        else:
            settings[key] = value
    if not settings.get("effects"):
        errors.append("There is no line that begins with `effects=`")
    chain = settings.pop("effects", "")
    # An effect with presets of its own writes their values over the settings, unless it is told that this was done
    for effect in EFFECTS.intersection(chain.split(":")):
        own = [k for k in settings if re.match(effect + "[A-Z]", k)]
        applied = settings.get(effect + "PresetApplied")
        preset = next((settings[k] for k in own if k.endswith("Preset")), None)
        if effect + "PresetApplied" in OPTIONS and any("Preset" not in k for k in own) and (not applied or applied != preset):
            errors.append(f"The settings of `{effect}` would be lost without its preset and `{effect}PresetApplied`. **Share My Look** in the overlay writes both")
    return [f"effects={chain}"] + [f"{k}={v}" for k, v in sorted(settings.items())], errors, left_out


def shown(words):
    """Words of a stranger in a comment: only plain letters, so that nobody is mentioned and nothing is linked"""
    return ", ".join("`" + (re.sub(r"[^A-Za-z0-9_-]", "?", w)[:40] or "?") + "`" for w in words[:10])


def file_name(name):
    return re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


def read_file(path):
    text = path.read_text(encoding="ascii")
    return dict(re.findall(r"^# (\w+): (.*)$", text, re.M)), [l for l in text.splitlines() if l and l[0] != "#"]


def existing():
    return {path.stem: read_file(path) for path in sorted(PRESETS.glob("*.conf"))}


def read_issue(issue):
    """The form makes a body of '### <label>' lines with the answers under them. The first of each label counts."""
    found, current = {}, None
    for line in (issue.get("body") or "").replace("\r", "").split("\n"):
        label = FIELDS.get(line[4:].strip()) if line.startswith("### ") else None
        if line.startswith("### "):
            current = label if label not in found else None
            if current:
                found[current] = []
        elif current:
            found[current].append(line)
    fields = {}
    for key, lines in found.items():
        text = "\n".join(l for l in lines if not l.startswith("```")).strip()
        fields[key] = "" if text == "_No response_" else text
    return fields


def compared(text):
    """The pictures of Share My Look in order: HDR first, then the preset on and off, below each other as they are wide. Only addresses of
    GitHub's own uploads get through, and nothing else of what stands around them."""
    found = {}
    upload = r"https://github\.com/user-attachments/assets/[0-9a-f-]{36}"
    for tag in re.findall(r"<img [^<>]{1,500}>|!\[[^\]\n]{0,200}\]\([^)\s]{1,200}\)", text):
        name = re.search(r'alt="[^"]*-(hdr|sdr|off)(?:\.jpg)?"|^!\[[^\]]*-(hdr|sdr|off)(?:\.jpg)?\]', tag)
        address = re.search(rf'src="({upload})"|\(({upload})\)$', tag)
        if name and address:
            found.setdefault(name[1] or name[2], address[1] or address[2])
    if len(found) < 2:
        return ""
    titles = (("hdr", "Preset on, HDR"), ("sdr", "Preset on, SDR" if "hdr" in found else "Preset on"), ("off", "Preset off"))
    return "".join(f"\n**{title}**\n\n![{title}]({found[key]})\n" for key, title in titles if key in found)


def check_issue(issue):
    fields, errors, notes = read_issue(issue), [], []
    author = issue["user"]["login"]
    if not re.fullmatch(r"[A-Za-z0-9-]{1,39}", author):
        errors.append("This account can't share presets")
    for key, longest in LONGEST.items():
        text = fields[key] = " ".join(fields.get(key, "").split())
        label = next(l for l, k in FIELDS.items() if k == key)
        # Names of games often have such signs, and the player did not type them
        if key == "game":
            text = fields[key] = "".join(TEXT.findall(text))[:longest].strip()
        if len(text) > longest or not TEXT.fullmatch(text):
            errors.append(f"**{label}:** up to {longest} plain English letters, digits and simple signs")
    name = file_name(fields["name"])
    if len(name) < 3:
        errors.append("**Preset name:** at least three letters")
    if not re.search(r"^- \[[xX]\] I made this preset", fields.get("permission", ""), re.M):
        errors.append("**Permission:** the box is not ticked")
    if len(fields["about"]) < 10:
        errors.append("**What makes it unique?** Tell the others in a sentence, so that they know when to use it")
    lines, wrong, left_out = check_settings(fields.get("preset", ""))
    errors += wrong
    if left_out:
        notes.append("Left out, as they are not settings of a built-in effect in this version: " + shown(left_out))

    presets = existing()
    if name in presets:
        if presets[name][0].get("by", "").lower() == author.lower():
            notes.append("This replaces your earlier preset with the same name.")
        else:
            errors.append("**Preset name:** another player's preset has it already")
    same = [other for other, (_, theirs) in presets.items() if theirs == lines and other != name]
    if same:
        errors.append(f"`{same[0]}` has exactly the same settings")

    head = [f"# name: {fields['name']}", f"# by: {author}"]
    head += [f"# {key}: {fields[key]}" for key in ("game", "about") if fields[key]]
    head.append(f"# issue: {int(issue['number'])}")
    return name, "\n".join(head + lines) + "\n", errors, notes


def issue_command(event_file, comment_file, commit_file=None):
    issue = json.loads(Path(event_file).read_text())["issue"]
    name, content, errors, notes = check_issue(issue)
    listed = "".join(f"- {n}\n" for n in notes)
    if errors:
        comment = "This preset can't be added yet:\n\n" + "".join(f"- {e}\n" for e in errors) + listed
        comment += "\nEdit the issue (the three dots at its top right) and it is checked again."
    elif commit_file:
        (PRESETS / f"{name}.conf").write_text(content)
        user = issue["user"]
        Path(commit_file).write_text(
            f"feat: in presets add {name}\n\nSent in with #{int(issue['number'])}\n\n"
            f"Co-authored-by: {user['login']} <{int(user['id'])}+{user['login']}@users.noreply.github.com>\n")
        comment = "Added, thank you! It is in the **Presets** tab from the next version on.\n\n"
        comment += f"```ini\n{content}```\n" + listed
    else:
        comment = "Thank you, this preset is complete. The maintainer looks at it next. This is what would be added:\n\n"
        comment += f"```ini\n{content}```\n" + listed + compared(read_issue(issue).get("pictures", ""))
    Path(comment_file).write_text(comment)
    # For the title of the issue, which the form can't fill in
    title = "Preset: " + re.search(r"^# name: (.*)$", content, re.M).group(1)
    Path(comment_file).with_name("title.txt").write_text(title if not errors else "Preset: not complete yet")
    return 1 if errors and commit_file else 0


def check_command():
    failed = 0
    for path in sorted(PRESETS.glob("*.conf")):
        try:
            head, lines = read_file(path)
            _, errors, left_out = check_settings("\n".join(lines))
        except UnicodeDecodeError:
            head, errors, left_out = {}, ["it has signs that are not plain ASCII"], []
        if file_name(head.get("name", "")) != path.stem:
            errors.append("the file is not named after the preset")
        if left_out:
            errors.append("these options are gone, rename them here too: " + ", ".join(left_out))
        for error in errors:
            print(f"presets/{path.name}: {error}")
        failed += bool(errors)
    print(f"{len(list(PRESETS.glob('*.conf')))} presets, {failed} with problems")
    return 1 if failed else 0


if __name__ == "__main__":
    args = sys.argv[1:]
    if args == ["check"]:
        sys.exit(check_command())
    if len(args) == 3 and args[0] == "issue":
        sys.exit(issue_command(args[1], args[2]))
    if len(args) == 5 and args[0] == "issue" and args[3] == "--add":
        sys.exit(issue_command(args[1], args[2], args[4]))
    sys.exit(__doc__)
