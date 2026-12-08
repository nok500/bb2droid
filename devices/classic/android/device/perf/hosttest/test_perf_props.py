#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Host test of the performance property files of the device tree (perf/*.prop).

    python3 -I devices/classic/android/device/perf/hosttest/test_perf_props.py

Checks, without a build or a phone:
  - the licence header; that every line is blank, a comment or key=value in the form the build
    (build/make/tools/post_process_props.py) and init accept: no space around "=", no "?=", a
    legal property name, a value without spaces or shell characters, at most 91 bytes unless the
    name starts with "ro.";
  - that a comment stands directly above every group of properties;
  - no key twice, and no key that the rest of the device tree sets (its .prop files, the
    PRODUCT_*_PROPERTIES of its makefiles, setprop in its init scripts): with two places, which
    value wins depends on the order in which init reads them;
  - that every key has a rule in RULES below and its value is in range, and that the sizes of
    the pre-forked process pool agree with each other;
  - that keys decided against (FORBIDDEN) are absent;
  - that BoardConfig.mk, where it names a file of perf/, adds it to the property list of the
    partition the file is named after.
Every check is a function that returns a list of problems. The class Checks runs them on made-up
files with one mistake each, so that a check that finds nothing is noticed; the class PerfFiles
runs them on the real files.
"""
import os
import re
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PERF = os.path.dirname(HERE)
DEVICE = os.path.dirname(PERF)
BOARD = os.path.join(DEVICE, 'BoardConfig.mk')
sys.dont_write_bytecode = True

HEADER = ['# SPDX-License-Identifier: Apache-2.0', '# Copyright The bb2droid Authors']
# init's IsLegalPropertyName: letters, digits, "_-@:", and dots that neither start, end nor double.
NAME = re.compile(r'[A-Za-z0-9_@:-]+(?:\.[A-Za-z0-9_@:-]+)*\Z')
VALUE = re.compile(r'[A-Za-z0-9._:,/@+-]+\Z')
# PROP_VALUE_MAX of bionic, which post_process_props.py enforces for names outside ro.
PROP_VALUE_MAX = 91
# The value 12L gives both madvise limits for every device (build/make/target/product/runtime_libart.mk).
AOSP_MADVISE_LIMIT = 104857600
# The build variable that adds a property file to each partition's build.prop (build/make/core/sysprop.mk).
PARTITION_VARIABLE = {
    'product.prop': 'TARGET_PRODUCT_PROP',
    'system.prop': 'TARGET_SYSTEM_PROP',
    'vendor.prop': 'TARGET_VENDOR_PROP',
}
USAP = 'persist.device_config.runtime_native.'
MAKE_PROPERTIES = re.compile(r'\s*(PRODUCT_[A-Z_]*PROPERTIES|PRODUCT_[A-Z_]*PROPERTY_OVERRIDES)\s*[:+?]?=(.*)\Z')
BOARD_LINE = re.compile(r'\s*(TARGET_[A-Z]+_PROP)\s*[:+]?=\s*\$\(DEVICE_PATH\)/perf/([A-Za-z0-9_.-]+)\s*\Z')


def boolean(value):
    return None if value in ('true', 'false') else 'not true or false'


def integer(low, high, step=1):
    def check(value):
        if not re.fullmatch(r'0|[1-9][0-9]*', value):
            return 'not a decimal integer'
        number = int(value)
        if not low <= number <= high:
            return 'outside %d..%d' % (low, high)
        if number % step:
            return 'not a multiple of %d' % step
        return None
    return check


# Every key a perf file may set, with the range a value must be in. A new key needs a rule here,
# which makes its author write down what a sane value is.
RULES = {
    # Pool of pre-forked app processes (frameworks/base ZygoteServer.java accepts up to 100). On a
    # 2 GiB phone with two cores a few waiting processes are enough; each costs memory.
    USAP + 'usap_pool_enabled': boolean,
    USAP + 'usap_pool_size_max': integer(2, 4),
    USAP + 'usap_pool_size_min': integer(1, 3),
    USAP + 'usap_refill_threshold': integer(1, 4),
    USAP + 'usap_pool_refill_delay_ms': integer(0, 60000),
    # ART read-ahead of an app's .vdex and .odex: from none (0) up to the AOSP value, whole pages.
    'dalvik.vm.madvise.vdexfile.size': integer(0, AOSP_MADVISE_LIMIT, 4096),
    'dalvik.vm.madvise.odexfile.size': integer(0, AOSP_MADVISE_LIMIT, 4096),
}

# Keys decided against (see the head of perf/product.prop). A name ending in "." is a prefix.
FORBIDDEN = (
    ('ro.config.low_ram', 'Play hides apps from a low-RAM device and apps cut features'),
    ('ro.lmk.', 'lmkd runs in in-kernel mode on this kernel and ignores them'),
    ('ro.hwui.', 'the 12L HWUI has no reader for them'),
)


def read(path):
    with open(path, encoding='utf-8') as source:
        return source.read()


def parse(text):
    """(entries, problems) of a property file. entries: (line number, key, value)."""
    entries, problems = [], []
    lines = text.split('\n')
    if lines[:2] != HEADER:
        problems.append(('header', 1, 'the first two lines are not the licence header'))
    if not text.isascii():
        problems.append(('syntax', 0, 'a character outside ASCII'))
    if not text.endswith('\n'):
        problems.append(('syntax', len(lines), 'no newline at the end'))
    for number, line in enumerate(lines, 1):
        if not line or line.startswith('#'):
            continue
        if line != line.strip():
            problems.append(('syntax', number, 'white space at the start or the end of the line'))
            continue
        if '=' not in line:
            problems.append(('syntax', number, 'neither a comment nor key=value'))
            continue
        key, value = line.split('=', 1)
        if key.endswith('?'):
            problems.append(('syntax', number, 'an optional assignment (?=)'))
            continue
        if key != key.rstrip() or value != value.lstrip():
            problems.append(('syntax', number, 'space around ='))
            continue
        if not NAME.match(key):
            problems.append(('name', number, 'not a legal property name'))
            continue
        if not VALUE.match(value):
            problems.append(('value', number, 'empty, or a character outside [A-Za-z0-9._:,/@+-]'))
        elif len(value) > PROP_VALUE_MAX and not key.startswith('ro.'):
            problems.append(('length', number, 'longer than %d bytes' % PROP_VALUE_MAX))
        entries.append((number, key, value))
    return entries, problems


def unexplained(text, entries):
    """Groups of properties (lines next to each other) without a comment line directly above."""
    lines = text.split('\n')
    keyed = {number for number, _, _ in entries}
    problems = []
    for number, key, _ in entries:
        above = number - 1
        while above in keyed:
            above -= 1
        if above < 1 or not lines[above - 1].startswith('#') or lines[above - 1].strip() == '#':
            problems.append(('comment', number, '%s has no comment directly above its group' % key))
    return problems


def usap_problems(values):
    """The pool sizes, which zygote only takes when they agree (ZygoteServer.fetchUsapPoolPolicyProps)."""
    def get(name):
        return values.get(USAP + name)
    problems = []
    if get('usap_pool_enabled') == 'true' and get('usap_pool_size_max') is None:
        problems.append(('usap', 0, 'the pool is on without usap_pool_size_max: 12L then keeps up to 10 processes'))
    try:
        size_max = int(get('usap_pool_size_max') or 10)
        size_min = int(get('usap_pool_size_min') or 1)
        threshold = int(get('usap_refill_threshold') or size_max // 2)
    except ValueError:
        return problems  # the range check reports the value
    if size_min >= size_max:
        problems.append(('usap', 0, 'usap_pool_size_min is not below usap_pool_size_max: zygote falls back to 10 and 1'))
    if not 1 <= threshold <= size_max:
        problems.append(('usap', 0, 'usap_refill_threshold is not within 1..usap_pool_size_max'))
    return problems


def board_problems(board_text, names):
    """Lines of BoardConfig.mk that name a file of perf/, and the names of the perf files."""
    problems = []
    for name in names:
        if name not in PARTITION_VARIABLE:
            problems.append(('file-name', 0, '%s: name a property file after its partition (%s)'
                             % (name, ', '.join(sorted(PARTITION_VARIABLE)))))
    for number, line in enumerate(board_text.split('\n'), 1):
        if 'perf/' not in line or line.lstrip().startswith('#'):
            continue
        match = BOARD_LINE.match(line)
        if not match:
            problems.append(('board', number, 'a line that names perf/ is not "TARGET_<PARTITION>_PROP += '
                                              '$(DEVICE_PATH)/perf/<file>"'))
        elif match.group(2) not in names:
            problems.append(('board', number, 'names perf/%s, which does not exist' % match.group(2)))
        elif PARTITION_VARIABLE.get(match.group(2)) != match.group(1):
            problems.append(('board', number, 'adds perf/%s to %s' % (match.group(2), match.group(1))))
    return problems


def check(files, other_keys, board_text):
    """Problems of the perf files {name: text}: (file, kind, line, detail), [] when all is well."""
    problems, values, places = [], {}, {}
    for name in sorted(files):
        text = files[name]
        entries, found = parse(text)
        found += unexplained(text, entries)
        for number, key, value in entries:
            places.setdefault(key, []).append('%s:%d' % (name, number))
            values[key] = value
            for prefix, why in FORBIDDEN:
                if key == prefix or (prefix.endswith('.') and key.startswith(prefix)):
                    found.append(('forbidden', number, '%s: %s' % (key, why)))
            rule = RULES.get(key)
            if rule is None:
                found.append(('unknown', number, '%s has no rule in RULES of this test' % key))
            else:
                error = rule(value)
                if error:
                    found.append(('range', number, '%s=%s: %s' % (key, value, error)))
            if key in other_keys:
                found.append(('conflict', number, '%s is also set in %s' % (key, ', '.join(other_keys[key]))))
        problems += [(name,) + problem for problem in found]
    for key, where in sorted(places.items()):
        if len(where) > 1:
            problems.append(('perf', 'duplicate', 0, '%s in %s' % (key, ', '.join(where))))
    problems += [('perf',) + problem for problem in usap_problems(values)]
    problems += [('BoardConfig.mk',) + problem for problem in board_problems(board_text, sorted(files))]
    return problems


def makefile_property_keys(text):
    """(key, line number) of each key=value of a PRODUCT_*_PROPERTIES assignment, continuation lines included."""
    keys = []
    lines = text.split('\n')
    index = 0
    while index < len(lines):
        match = MAKE_PROPERTIES.match(lines[index])
        if match:
            rest = match.group(2)
            while True:
                body = rest.split('#', 1)[0].rstrip()
                for word in body.rstrip('\\').split():
                    if '=' in word:
                        keys.append((word.split('=', 1)[0].rstrip('?'), index + 1))
                if not body.endswith('\\') or index + 1 >= len(lines):
                    break
                index += 1
                rest = lines[index]
        index += 1
    return keys


def device_tree_keys(root, skip):
    """{key: [place, ...]} of the properties that the tree under root sets outside the folder skip."""
    found = {}
    for folder, dirs, files in os.walk(root):
        dirs[:] = sorted(d for d in dirs if os.path.join(folder, d) != skip)
        for name in sorted(files):
            path = os.path.join(folder, name)
            relative = os.path.relpath(path, root)
            keys = []
            if name.endswith('.prop'):
                for number, line in enumerate(read(path).split('\n'), 1):
                    line = line.strip()
                    if line and not line.startswith('#') and '=' in line:
                        keys.append((line.split('=', 1)[0].strip().rstrip('?'), number))
            elif name.endswith('.mk'):
                keys = makefile_property_keys(read(path))
            elif name.endswith('.rc'):
                for number, line in enumerate(read(path).split('\n'), 1):
                    words = line.split()
                    if len(words) >= 2 and words[0] == 'setprop':
                        keys.append((words[1], number))
            for key, number in keys:
                found.setdefault(key, []).append('%s:%d' % (relative, number))
    return found


def perf_files():
    return {name: read(os.path.join(PERF, name)) for name in sorted(os.listdir(PERF)) if name.endswith('.prop')}


def kinds(problems):
    return sorted(set(problem[1] for problem in problems))


GOOD = HEADER + ['#', '# Why this value.', 'dalvik.vm.madvise.vdexfile.size=16777216', '']
GOOD_BOARD = 'TARGET_PRODUCT_PROP += $(DEVICE_PATH)/perf/product.prop\n'


class Checks(unittest.TestCase):
    """Each check finds the one mistake of a made-up file."""

    def problems(self, lines, other=None, board=GOOD_BOARD, name='product.prop'):
        return check({name: '\n'.join(lines)}, other or {}, board)

    def test_a_good_file(self):
        self.assertEqual(self.problems(GOOD), [])
        self.assertEqual(self.problems(GOOD, board=''), [])

    def test_one_mistake_each(self):
        add = GOOD[:-1]
        cases = [
            ('header', ['# A file without the licence header'] + GOOD[2:]),
            ('syntax', add + ['dalvik.vm.madvise.odexfile.size = 4096', '']),
            ('syntax', add + ['dalvik.vm.madvise.odexfile.size?=4096', '']),
            ('syntax', add + [' dalvik.vm.madvise.odexfile.size=4096', '']),
            ('syntax', add + ['words without an equals sign', '']),
            ('syntax', add + ['dalvik.vm.madvise.odexfile.size=4096']),
            ('syntax', HEADER + ['# café'] + GOOD[2:]),
            ('name', add + ['dalvik..vm.madvise=4096', '']),
            ('value', add + ['dalvik.vm.madvise.odexfile.size=$(SIZE)', '']),
            ('value', add + ['dalvik.vm.madvise.odexfile.size=', '']),
            ('length', add + ['debug.made.up=' + '1' * (PROP_VALUE_MAX + 1), '']),
            ('comment', HEADER + ['', 'dalvik.vm.madvise.vdexfile.size=16777216', '']),
            ('comment', HEADER + ['# Why.', '#', 'dalvik.vm.madvise.vdexfile.size=16777216', '']),
            ('unknown', add + ['debug.made.up=1', '']),
            ('range', add + ['dalvik.vm.madvise.odexfile.size=209715200', '']),
            ('range', add + ['dalvik.vm.madvise.odexfile.size=1000', '']),
            ('range', add + ['dalvik.vm.madvise.odexfile.size=16m', '']),
            ('range', add + [USAP + 'usap_pool_enabled=yes', '']),
            ('range', add + [USAP + 'usap_pool_size_max=10', '']),
            ('forbidden', add + ['ro.config.low_ram=false', '']),
            ('forbidden', add + ['ro.lmk.kill_heaviest_task=true', '']),
            ('forbidden', add + ['ro.hwui.texture_cache_size=48', '']),
            ('duplicate', add + ['dalvik.vm.madvise.vdexfile.size=0', '']),
            ('usap', add + [USAP + 'usap_pool_enabled=true', '']),
            ('usap', add + [USAP + 'usap_pool_size_max=2', USAP + 'usap_pool_size_min=2', '']),
            ('usap', add + [USAP + 'usap_pool_size_max=3', USAP + 'usap_pool_size_min=1',
                            USAP + 'usap_refill_threshold=4', '']),
        ]
        for kind, lines in cases:
            with self.subTest(kind=kind, line=lines[-2] if len(lines) > 1 else lines[-1]):
                self.assertIn(kind, kinds(self.problems(lines)))

    def test_a_key_the_device_tree_sets(self):
        other = {'dalvik.vm.madvise.vdexfile.size': ['vendor.prop:12']}
        self.assertEqual(kinds(self.problems(GOOD, other=other)), ['conflict'])

    def test_board_config_lines(self):
        cases = [
            'TARGET_VENDOR_PROP += $(DEVICE_PATH)/perf/product.prop\n',
            'TARGET_SYSTEM_PROP += $(DEVICE_PATH)/perf/vendor.prop\n',
            '-include $(DEVICE_PATH)/perf/perf.mk\n',
            'TARGET_PRODUCT_PROP += device/blackberry/classic/perf/product.prop\n',
        ]
        for board in cases:
            with self.subTest(board=board.strip()):
                self.assertEqual(kinds(self.problems(GOOD, board=board)), ['board'])
        self.assertEqual(self.problems(GOOD, board='# perf/product.prop is read by sysprop.mk\n'), [])
        self.assertEqual(kinds(self.problems(GOOD, board='', name='tuning.prop')), ['file-name'])

    def test_collector_reads_props_makefiles_and_init_scripts(self):
        with tempfile.TemporaryDirectory() as root:
            def put(relative, text):
                path = os.path.join(root, relative)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, 'w', encoding='utf-8') as target:
                    target.write(text)
            put('system.prop', '# x\na.b=1\n#c.d=2\n')
            put('device.mk', 'PRODUCT_SYSTEM_PROPERTIES += \\\n    e.f=1 \\\n    g.h?=2\nPRODUCT_PACKAGES += i.j\n')
            put('etc/init.x.rc', 'on boot\n    setprop k.l 1\n    write /proc/x 1\n')
            put('perf/product.prop', 'm.n=1\n')
            found = device_tree_keys(root, os.path.join(root, 'perf'))
        self.assertEqual(sorted(found), ['a.b', 'e.f', 'g.h', 'k.l'])
        self.assertEqual(found['g.h'], ['device.mk:3'])
        self.assertEqual(found['k.l'], [os.path.join('etc', 'init.x.rc') + ':2'])


class PerfFiles(unittest.TestCase):
    """The real files of perf/ against the real device tree."""

    def test_every_check_passes(self):
        files = perf_files()
        self.assertTrue(files, 'no property file in perf/')
        for name, text in files.items():
            self.assertTrue(parse(text)[0], '%s sets no property' % name)
        problems = check(files, device_tree_keys(DEVICE, PERF), read(BOARD))
        self.assertEqual(problems, [], '\n'.join('%s %s line %d: %s' % problem for problem in problems))

    def test_collector_finds_every_kind_of_source_in_the_device_tree(self):
        places = [place for where in device_tree_keys(DEVICE, PERF).values() for place in where]
        self.assertLessEqual({'.prop', '.mk', '.rc'}, {os.path.splitext(place.rsplit(':', 1)[0])[1] for place in places})
        self.assertFalse([place for place in places if place.startswith('perf' + os.sep)])


if __name__ == '__main__':
    unittest.main(verbosity=1)
