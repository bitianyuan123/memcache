#!/usr/bin/env python3
# Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved.
# MemCache_Hybrid is licensed under Mulan PSL v2.
# You can use this software according to the terms and conditions of the Mulan PSL v2.
# You may obtain a copy of Mulan PSL v2 at:
#          http://license.coscl.org.cn/MulanPSL2
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
# EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
# MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
# See the Mulan PSL v2 for more details.

"""Fail on new or increased Lizard threshold violations introduced by a PR."""

import argparse
import os
import re
import subprocess
from collections import Counter, defaultdict, deque
from dataclasses import dataclass
from pathlib import PurePosixPath
from textwrap import dedent

import lizard


LIMITS = (("CCN", "cyclomatic_complexity", 10), ("NLOC", "nloc", 50))
LANGUAGES = {"cpp", "python", "go"}
EXCLUDED_DIRS = {"test", "tests", "third_party", "3rdparty"}


@dataclass
class Function:
    file_key: str
    info: lizard.FunctionInfo
    source: str

    @property
    def source_without_name(self):
        name = self.info.unqualified_name
        if name.isidentifier():
            return re.sub(rf"\b{re.escape(name)}(?=\s*\()", "", self.source, count=1)
        return self.source


def git(*args):
    return subprocess.check_output(["git", *args])


def changed_paths(base, head):
    changes = git("diff", "--name-status", "-z", "--find-renames", "--diff-filter=ADMRT", base, head)
    fields = iter(changes.rstrip(b"\0").split(b"\0")) if changes else iter(())
    for status in fields:
        path = os.fsdecode(next(fields))
        if status.startswith(b"R"):
            yield path, os.fsdecode(next(fields))
        else:
            yield (None if status == b"A" else path), (None if status == b"D" else path)


def in_scope(filename):
    if filename is None:
        return False
    path = PurePosixPath(filename)
    if path.parts[0] != "src" or EXCLUDED_DIRS.intersection(path.parts[:-1]):
        return False
    reader = lizard.get_reader_for(filename)
    return reader is not None and bool(LANGUAGES.intersection(reader.language_names))


def functions_at(commit, path, file_key):
    source = git("show", f"{commit}:{path}").decode("utf-8-sig", errors="replace")
    lines = source.splitlines()
    functions = lizard.analyze_file.analyze_source_code(path, source).function_list
    return [
        Function(file_key, info, dedent("\n".join(lines[info.start_line - 1 : info.end_line]))) for info in functions
    ]


def pair_functions(before, after, key, *, unique=False):
    available = defaultdict(deque)
    for function in before:
        available[key(function)].append(function)
    counts_after = Counter(map(key, after)) if unique else None
    paired, unmatched = [], []
    for function in after:
        identity = key(function)
        candidates = available[identity]
        if candidates and (counts_after is None or len(candidates) == counts_after[identity] == 1):
            paired.append((candidates.popleft(), function))
        else:
            unmatched.append(function)
    return paired, [function for candidates in available.values() for function in candidates], unmatched


def compare_functions(before, after):
    # Pair identical definitions first so repeated signatures do not shift when one is inserted.
    paired, before, after = pair_functions(before, after, lambda f: (f.file_key, f.info.long_name, f.source))
    by_signature, before, after = pair_functions(before, after, lambda f: (f.file_key, f.info.long_name))
    by_name, before, after = pair_functions(before, after, lambda f: (f.file_key, f.info.name), unique=True)
    moved, before, after = pair_functions(before, after, lambda f: (f.info.long_name, f.source))
    renamed, _, after = pair_functions(before, after, lambda f: f.source_without_name, unique=True)
    yield from paired
    yield from by_signature
    yield from by_name
    yield from moved
    yield from renamed
    yield from ((None, function) for function in after)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", help="PR target commit")
    parser.add_argument("head", help="Commit checked out for PR code checks")
    args = parser.parse_args()
    target, head = (
        git("rev-parse", "--verify", "--end-of-options", f"{rev}^{{commit}}").decode().strip()
        for rev in (args.target, args.head)
    )
    base = git("merge-base", target, head).decode().strip()
    before, after = [], []
    changed_files = 0
    for old_path, new_path in changed_paths(base, head):
        old_in_scope, new_in_scope = in_scope(old_path), in_scope(new_path)
        if not (old_in_scope or new_in_scope):
            continue
        changed_files += 1
        file_key = old_path if old_in_scope else new_path
        if old_in_scope:
            before.extend(functions_at(base, old_path, file_key))
        if new_in_scope:
            after.extend(functions_at(head, new_path, file_key))

    regressions = 0
    for old, new in compare_functions(before, after):
        violations = []
        for label, metric, limit in LIMITS:
            current = getattr(new.info, metric)
            previous = getattr(old.info, metric) if old else None
            if current > limit and (previous is None or current > previous):
                change = str(current) if previous is None else f"{previous} -> {current}"
                violations.append(f"{label} {change} (limit {limit})")
        if violations:
            regressions += 1
            print(f"{new.info.filename}:{new.info.start_line}: error: {new.info.long_name}: {', '.join(violations)}")
    print(
        "CCN is cyclomatic complexity (an estimate of independent paths through a function). "
        "NLOC counts non-blank, non-comment lines of code."
    )
    print(
        "Scores are shown as baseline -> PR when a matching baseline function exists. "
        "A regression is a new threshold violation or an increase in an already over-limit metric."
    )
    print(f"Lizard checked {changed_files} changed source files and found {regressions} function regressions.")
    return int(regressions > 0)


if __name__ == "__main__":
    raise SystemExit(main())
