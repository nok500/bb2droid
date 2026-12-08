#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright The bb2droid Authors
"""Static host test of the torch-only camera HAL camera.q20 (Q20_CAMERA_HAL=torch). Run by run.sh.

  camera.c          the characteristics: one back-facing camera (facing and orientation with one value each, which
                    the camera service needs when an app opens it), a flash unit, no capability at all (so no
                    BACKWARD_COMPATIBLE: API 1 and CameraX list no camera; no SYSTEM_CAMERA, which would hide the
                    torch from SystemUI), a stream map with an IMPLEMENTATION_DEFINED output and both duration
                    tables for the same streams (else reading it throws in an app), every key listed in the
                    characteristics key list; module API 2.4, device API 3.3 to 3.5 (3.2 crashes the wrapper
                    without CONTROL_AVAILABLE_SCENE_MODES); set_torch_mode() returns 0, -EINVAL or -EUSERS only
                    (anything else becomes an IllegalArgumentException that SystemUI does not catch); open() switches
                    the torch off and fails with -ENODEV; no vendor tags, no open_legacy.
  torch.h, torch.c, torch_node.c
                    the only path any source names is /sys/class/leds/torch/brightness; the node is never created or
                    truncated and only 0 or 1 is written; q20_torch_set() fails with -EUSERS only.
  init.q20.camera.rc, sepolicy/, manifest_camera.xml, q20-camera-flash.xml, camera.prop, Android.bp
                    the node's owner becomes cameraserver with no group or other write; it gets a type of its own
                    that only the camera HAL may write; the provider is declared as ICameraProvider 2.4 legacy/0;
                    the feature file declares the flash alone; hw_get_module finds camera.q20.
  device.mk, BoardConfig.mk, flavours.json, the boot configurations
                    dev builds it by default, standard fixes none; product and board configuration agree; the dev boot
                    configuration switches the kernel's torch on and the default one does not.

Every check is also run against altered copies, which it must refuse. No phone, no Android source tree, no network.
"""
import json
import os
import re
import sys
import unittest
import xml.etree.ElementTree as ET

HERE = os.path.dirname(os.path.abspath(__file__))
CAMERA = os.path.dirname(HERE)
DEVICE = os.path.dirname(CAMERA)
ROOT = os.path.abspath(os.path.join(DEVICE, '..', '..', '..', '..'))
NODE = '/sys/class/leds/torch/brightness'
REAL_NODE = '/sys/devices/platform/q20-torch/leds/torch/brightness'
SOURCES = ('camera.c', 'torch.c', 'torch_node.c', 'torch.h')
# Keys the framework or the apps that only look need, with the values they must have (None: any one value).
REQUIRED = {
    'ANDROID_LENS_FACING': ['ANDROID_LENS_FACING_BACK'],
    'ANDROID_SENSOR_ORIENTATION': None,
    'ANDROID_FLASH_INFO_AVAILABLE': ['ANDROID_FLASH_INFO_AVAILABLE_TRUE'],
    'ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL': None,
}
KEY_LISTS = ('ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS', 'ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS',
             'ANDROID_REQUEST_AVAILABLE_RESULT_KEYS')
STREAM_TAGS = ('ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS', 'ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS',
               'ANDROID_SCALER_AVAILABLE_STALL_DURATIONS')


class Refused(Exception):
    pass


def text(*path):
    with open(os.path.join(*path), encoding='utf-8') as source:
        return source.read()


def strip_c_comments(source):
    return re.sub(r'//[^\n]*', '', re.sub(r'/\*.*?\*/', ' ', source, flags=re.S))


def function(source, name):
    """The body of a C function defined in source."""
    found = re.search(r'\b%s\([^)]*\)\s*\{' % re.escape(name), source)
    if not found:
        raise Refused('no function %s' % name)
    depth, i = 1, found.end()
    while depth:
        if i >= len(source):
            raise Refused('unbalanced function %s' % name)
        depth += {'{': 1, '}': -1}.get(source[i], 0)
        i += 1
    return source[found.end():i - 1]


# ---------------------------------------------------------------- camera.c

def arrays(code):
    """name -> list of value words of every static const array."""
    out = {}
    for name, body in re.findall(r'static const \w+ (k_\w+)\[\] = \{(.*?)\};', code, re.S):
        out[name] = [word.strip() for word in body.replace('\n', ' ').split(',') if word.strip()]
    return out


def characteristics(code):
    """tag -> list of value words ([] for an empty entry), in table order."""
    values = arrays(code)
    table = re.search(r'\} k_characteristics\[\] = \{(.*?)\};', code, re.S)
    if not table:
        raise Refused('no characteristics table')
    out = {}
    for kind, args in re.findall(r'Q20_(ENTRY|EMPTY)\(([^)]*)\)', table.group(1)):
        args = [arg.strip() for arg in args.split(',')]
        tag = args[0]
        if tag in out:
            raise Refused('%s given twice' % tag)
        if kind == 'EMPTY':
            out[tag] = []
        else:
            if args[1] not in values:
                raise Refused('%s names no array %s' % (tag, args[1]))
            out[tag] = values[args[1]]
    return out


def check_camera_c(source):
    code = strip_c_comments(source)
    chars = characteristics(code)
    for tag, want in REQUIRED.items():
        if tag not in chars or len(chars[tag]) != 1:
            raise Refused('%s must be there with exactly one value, not %s' % (tag, chars.get(tag)))
        if want is not None and chars[tag] != want:
            raise Refused('%s is %s, not %s' % (tag, chars[tag], want))
    if chars.get('ANDROID_REQUEST_AVAILABLE_CAPABILITIES') != []:
        raise Refused('the camera declares capabilities %s: none (no BACKWARD_COMPATIBLE: it takes no pictures; '
                      'no SYSTEM_CAMERA: the flashlight tile would lose it)' % chars.get('ANDROID_REQUEST_AVAILABLE_CAPABILITIES'))
    if re.search(r'REQUEST_AVAILABLE_CAPABILITIES_\w+', code):
        raise Refused('a capability value appears in camera.c')
    streams = [chars.get(tag) for tag in STREAM_TAGS]
    if any(not value or len(value) % 4 for value in streams):
        raise Refused('the stream map needs all of %s in groups of four' % (STREAM_TAGS,))
    configs = [tuple(streams[0][i:i + 4]) for i in range(0, len(streams[0]), 4)]
    if not any(c[0] == 'HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED' and c[3] == 'ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT'
               for c in configs):
        raise Refused('no IMPLEMENTATION_DEFINED output in the stream map (StreamConfigurationMap throws)')
    for value in streams[1:]:
        if sorted(tuple(value[i:i + 3]) for i in range(0, len(value), 4)) != sorted(c[:3] for c in configs):
            raise Refused('the duration tables do not cover exactly the configured streams')
    listed = chars.get('ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS') or []
    if sorted(listed) != sorted(tag for tag in chars if tag not in KEY_LISTS):
        raise Refused('the characteristics key list %s does not match the keys given' % listed)
    for tag in KEY_LISTS[1:]:
        if tag not in chars:
            raise Refused('%s missing (CameraCharacteristics asserts it is there)' % tag)
    if not re.search(r'\.module_api_version = CAMERA_MODULE_API_VERSION_2_4,', code):
        raise Refused('module API must be 2.4 (set_torch_mode)')
    version = re.findall(r'device_version = CAMERA_DEVICE_API_VERSION_(\d_\d);', code)
    if len(version) != 1 or version[0] not in ('3_3', '3_4', '3_5'):
        raise Refused('device API %s: 3.3 to 3.5 (3.2 crashes the wrapper, 3.6 needs module API 2.5)' % version)
    for field in ('get_number_of_cameras', 'get_camera_info', 'set_callbacks', 'set_torch_mode'):
        if not re.search(r'\.%s = q20_\w+,' % field, code):
            raise Refused('%s must be set (the wrapper calls it without a check)' % field)
    for field in ('get_vendor_tag_ops', 'open_legacy'):
        if not re.search(r'\.%s = NULL,' % field, code):
            raise Refused('%s must be NULL' % field)
    if not re.search(r'conflicting_devices = NULL;\s*info->conflicting_devices_length = 0;', code):
        raise Refused('conflicting devices must be NULL with length 0')
    body = function(code, 'q20_set_torch_mode')
    returns = re.findall(r'return ([^;]*);', body)
    if returns != ['-EINVAL', 'q20_torch_set(g_torch, enabled) == 0 ? 0 : -EUSERS']:
        raise Refused('set_torch_mode returns %s: only 0, -EINVAL and -EUSERS' % returns)
    body = function(code, 'q20_open')
    if re.findall(r'return ([^;]*);', body) != ['-ENODEV'] or 'q20_torch_set(g_torch, 0)' not in body:
        raise Refused('open must switch the torch off and fail with -ENODEV')
    if not re.search(r'q20_torch_open\(&g_torch, Q20_TORCH_NODE,', code):
        raise Refused('the torch must be opened at Q20_TORCH_NODE')


def check_sources(sources):
    """sources: file name -> text of camera.c, torch.c, torch_node.c, torch.h."""
    if not re.search(r'#define Q20_TORCH_NODE "%s"\n' % re.escape(NODE), sources['torch.h']):
        raise Refused('Q20_TORCH_NODE must be %s' % NODE)
    for name, source in sources.items():
        for literal in re.findall(r'"([^"\n]*)"', strip_c_comments(source)):
            if re.match(r'/(sys|dev|proc|data|vendor|system)\b', literal) and literal != NODE:
                raise Refused('%s names the path %s; the HAL opens the torch node only' % (name, literal))
        if re.search(r'\b(limit_s|q20_torch_proc)\b', strip_c_comments(source)):
            raise Refused('%s touches limit_s or /proc/q20_torch, which stay root\'s' % name)
    node = re.sub(r'#include [^\n]*', '', strip_c_comments(sources['torch_node.c']))
    if re.search(r'O_CREAT|O_TRUNC|O_APPEND|creat\(', node):
        raise Refused('torch_node.c may create or truncate the node')
    if re.findall(r'"([^"]*)"', node) != ['1\\n', '0\\n']:
        raise Refused('torch_node.c writes %s: only "1\\n" and "0\\n"' % re.findall(r'"([^"]*)"', node))
    body = function(strip_c_comments(sources['torch.c']), 'q20_torch_set')
    if sorted(set(re.findall(r'rc = (-E\w+);', body))) != ['-EUSERS']:
        raise Refused('q20_torch_set fails with %s: -EUSERS only' % re.findall(r'rc = (-E\w+);', body))


# ---------------------------------------------------------------- init, SELinux, VINTF, feature, property

def check_rc(source):
    lines = [line.strip() for line in source.splitlines() if line.strip() and not line.strip().startswith('#')]
    if lines != ['on early-boot', 'chown cameraserver cameraserver %s' % NODE, 'chmod 0644 %s' % NODE]:
        raise Refused('init.q20.camera.rc: %s; the owner of the node and mode 0644 only' % lines)


def check_sepolicy(file_contexts, te):
    labels = [line.split() for line in file_contexts.splitlines() if line.strip() and not line.startswith('#')]
    if labels != [[REAL_NODE, 'u:object_r:q20_sysfs_torch:s0']]:
        raise Refused('file_contexts %s: the brightness node alone gets q20_sysfs_torch' % labels)
    rules = [line.strip() for line in te.splitlines() if line.strip() and not line.strip().startswith('#')]
    if 'type q20_sysfs_torch, sysfs_type, fs_type;' not in rules:
        raise Refused('the type q20_sysfs_torch is not defined as a sysfs type')
    for rule in rules:
        if rule.startswith('type '):
            if rule != 'type q20_sysfs_torch, sysfs_type, fs_type;':
                raise Refused('another type: %s' % rule)
            continue
        found = re.match(r'allow (\S+) (\S+):(\S+) ([\w{} ]+);$', rule)
        if not found or found.group(1) != 'hal_camera_default':
            raise Refused('rule %r: only hal_camera_default gets rules here' % rule)
        target, cls = found.group(2), found.group(3)
        if target == 'q20_sysfs_torch':
            if (cls, found.group(4)) != ('file', 'rw_file_perms'):
                raise Refused('rule %r' % rule)
        elif (target, cls, found.group(4)) not in (('sysfs_leds', 'dir', 'search'), ('sysfs_leds', 'lnk_file', 'read')):
            raise Refused('rule %r: the way to the node only (search, read of the link)' % rule)
    if 'allow hal_camera_default q20_sysfs_torch:file rw_file_perms;' not in rules:
        raise Refused('the camera HAL cannot write the node')


def check_manifest(root):
    hals = root.findall('hal')
    if root.tag != 'manifest' or root.get('type') != 'device' or len(hals) != 1:
        raise Refused('one HAL in a device manifest fragment')
    hal = hals[0]
    got = (hal.get('format'), hal.findtext('name'), hal.findtext('transport'), hal.findtext('version'),
           hal.findtext('interface/name'), [i.text for i in hal.iter('instance')])
    if got != ('hidl', 'android.hardware.camera.provider', 'hwbinder', '2.4', 'ICameraProvider', ['legacy/0']):
        raise Refused('manifest_camera.xml declares %s' % (got,))


def check_feature(root):
    if root.tag != 'permissions' or [(child.tag, dict(child.attrib)) for child in root] != [
            ('feature', {'name': 'android.hardware.camera.flash'})]:
        raise Refused('q20-camera-flash.xml must declare android.hardware.camera.flash alone')


def check_prop_and_bp(prop, bp):
    if [line for line in prop.splitlines() if line and not line.startswith('#')] != ['ro.hardware.camera=q20']:
        raise Refused('camera.prop must set ro.hardware.camera=q20 alone')
    for needed in ('name: "camera.q20",', 'vendor: true,', 'relative_install_path: "hw",', '"-Werror",', 'c_std: "gnu11",',
                   '"camera.c",', '"torch.c",', '"torch_node.c",', '"libcamera_metadata",'):
        if needed not in bp:
            raise Refused('Android.bp lacks %s' % needed)


# ---------------------------------------------------------------- build switches and boot configurations

CAMERA_DEFAULT = 'ifeq ($(BB2DROID_FLAVOUR),dev)\nQ20_CAMERA_HAL ?= torch\nelse\nQ20_CAMERA_HAL ?= none\nendif\n'


def check_build(device_mk, board, flavours):
    if CAMERA_DEFAULT not in device_mk or CAMERA_DEFAULT not in board:
        raise Refused('device.mk and BoardConfig.mk must compute the same default (dev: torch, else none)')
    start = device_mk.index('ifeq ($(Q20_CAMERA_HAL),torch)\n')
    block = device_mk[start:device_mk.index('\nendif\n', start)]
    for needed in ('android.hardware.camera.provider@2.4-impl', 'android.hardware.camera.provider@2.4-service',
                   'camera.q20', '$(LOCAL_PATH)/camera/init.q20.camera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/init.q20.camera.rc',
                   '$(LOCAL_PATH)/camera/q20-camera-flash.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/q20-camera-flash.xml'):
        if needed not in block:
            raise Refused('the torch block of device.mk lacks %s' % needed)
    code = '\n'.join(line for line in device_mk.splitlines() if not line.lstrip().startswith('#'))
    if re.search(r'camera\.provider|camera\.q20|android\.hardware\.camera[\w.-]*\.xml', code.replace(block, '')):
        raise Refused('device.mk adds camera pieces outside the torch block')
    for needed in ('DEVICE_MANIFEST_FILE += $(DEVICE_PATH)/manifest_camera.xml',
                   'TARGET_VENDOR_PROP += $(DEVICE_PATH)/camera/camera.prop',
                   'BOARD_VENDOR_SEPOLICY_DIRS += $(DEVICE_PATH)/camera/sepolicy'):
        found = board.find(needed)
        if found < 0 or board.rfind('ifeq ($(Q20_CAMERA_HAL),torch)\n', 0, found) < 0 or \
                board.rfind('endif', board.rfind('ifeq ($(Q20_CAMERA_HAL),torch)\n', 0, found), found) >= 0:
            raise Refused('BoardConfig.mk must add %s under Q20_CAMERA_HAL=torch only' % needed)
    data = json.loads(flavours)
    if data['flavours']['standard']['fixed_switches'].get('Q20_CAMERA_HAL') != 'none':
        raise Refused('the standard flavour must fix Q20_CAMERA_HAL=none (the release kernel has no torch)')
    if 'Q20_CAMERA_HAL' in data['flavours']['dev']['fixed_switches']:
        raise Refused('the dev flavour must not fix Q20_CAMERA_HAL')


def check_boot(development, default):
    dev = json.loads(development)['cmdline'].split()
    std = json.loads(default)['cmdline'].split()
    if [w for w in dev if w.startswith('q20_torch=')] != ['q20_torch=on']:
        raise Refused('development.json must switch the torch on once (q20_torch=on)')
    if any(w.startswith('q20_torch=') for w in std):
        raise Refused('default.json must not name the torch (release kernels have none)')
    # The kernel refuses every switch-on without these readings.
    for prefix in ('q20_batt=on', 'q20_thermal=on', 'q20_tft=pet'):
        if not any(w == prefix or w.startswith(prefix + ',') for w in dev):
            raise Refused('development.json lacks %s, without which the kernel refuses the torch' % prefix)


# ---------------------------------------------------------------- tests

class Base(unittest.TestCase):
    def refused(self, check, args, index, old, new, count=1):
        args = list(args)
        self.assertEqual(args[index].count(old), count, old)
        args[index] = args[index].replace(old, new)
        with self.assertRaises(Refused, msg=new):
            check(*args)


class CameraC(Base):
    def setUp(self):
        self.source = text(CAMERA, 'camera.c')

    def bad(self, old, new, count=1):
        self.refused(check_camera_c, [self.source], 0, old, new, count)

    def test_repository_file(self):
        check_camera_c(self.source)
        chars = characteristics(strip_c_comments(self.source))
        self.assertEqual(chars['ANDROID_LENS_FACING'], ['ANDROID_LENS_FACING_BACK'])
        self.assertEqual(chars['ANDROID_FLASH_INFO_AVAILABLE'], ['ANDROID_FLASH_INFO_AVAILABLE_TRUE'])

    def test_facing_and_flash(self):
        self.bad('{ANDROID_LENS_FACING_BACK}', '{ANDROID_LENS_FACING_FRONT}')
        self.bad('{ANDROID_FLASH_INFO_AVAILABLE_TRUE}', '{ANDROID_FLASH_INFO_AVAILABLE_FALSE}')
        self.bad('    Q20_ENTRY(ANDROID_SENSOR_ORIENTATION, k_orientation),\n', '')
        self.bad('{Q20_CAMERA_ORIENTATION}', '{Q20_CAMERA_ORIENTATION, 0}')

    def test_no_capability(self):
        self.bad('Q20_EMPTY(ANDROID_REQUEST_AVAILABLE_CAPABILITIES)',
                 'Q20_ENTRY(ANDROID_REQUEST_AVAILABLE_CAPABILITIES, k_caps)')
        self.bad('static const float k_max_zoom', 'static const uint8_t k_caps[] = '
                 '{ANDROID_REQUEST_AVAILABLE_CAPABILITIES_SYSTEM_CAMERA};\nstatic const float k_max_zoom')

    def test_stream_map(self):
        self.bad('    HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 640, 480, ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT,\n', '')
        self.bad('    Q20_ENTRY(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, k_stall_durations),\n', '')
        self.bad('    HAL_PIXEL_FORMAT_YCbCr_420_888, 640, 480, 33333333,\n', '')

    def test_key_lists(self):
        self.bad('    ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,\n', '')
        self.bad('    Q20_EMPTY(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS),\n', '')

    def test_versions(self):
        self.bad('CAMERA_DEVICE_API_VERSION_3_3;', 'CAMERA_DEVICE_API_VERSION_3_2;')
        self.bad('CAMERA_DEVICE_API_VERSION_3_3;', 'CAMERA_DEVICE_API_VERSION_3_6;')
        self.bad('CAMERA_MODULE_API_VERSION_2_4,', 'CAMERA_MODULE_API_VERSION_2_3,')

    def test_module_fields(self):
        self.bad('.set_callbacks = q20_set_callbacks,', '.set_callbacks = NULL,')
        self.bad('.get_vendor_tag_ops = NULL,', '.get_vendor_tag_ops = q20_vendor_tags,')
        self.bad('info->conflicting_devices_length = 0;', 'info->conflicting_devices_length = 1;')

    def test_torch_return_values(self):
        self.bad('== 0 ? 0 : -EUSERS;', '== 0 ? 0 : -EIO;')
        self.bad('== 0 ? 0 : -EUSERS;', '== 0 ? 0 : -ENOSYS;')
        self.bad('        return -EINVAL;\n    return q20_torch_set', '        return -ENODEV;\n    return q20_torch_set')

    def test_open(self):
        self.bad('        q20_torch_set(g_torch, 0);\n', '')
        self.bad('    return -ENODEV;\n}', '    return 0;\n}')


class Sources(Base):
    def setUp(self):
        self.sources = dict((name, text(CAMERA, name)) for name in SOURCES)

    def bad(self, name, old, new):
        sources = dict(self.sources)
        self.assertEqual(sources[name].count(old), 1, old)
        sources[name] = sources[name].replace(old, new)
        with self.assertRaises(Refused, msg=new):
            check_sources(sources)

    def test_repository_files(self):
        check_sources(self.sources)

    def test_node(self):
        self.bad('torch.h', '#define Q20_TORCH_NODE "%s"' % NODE, '#define Q20_TORCH_NODE "/sys/class/leds/flash/brightness"')
        self.bad('camera.c', 'rc = q20_torch_open(&g_torch, Q20_TORCH_NODE,',
                 'rc = q20_torch_open(&g_torch, "/sys/class/leds/torch/limit_s",')
        self.bad('torch_node.c', 'int fd = open(node, O_WRONLY | O_CLOEXEC);',
                 'int fd = open(node, O_WRONLY | O_CLOEXEC | O_CREAT, 0644);')
        self.bad('torch_node.c', 'on ? "1\\n" : "0\\n";', 'on ? "255\\n" : "0\\n";')
        self.bad('torch.c', '        rc = -EUSERS;\n        goto out;', '        rc = -EIO;\n        goto out;')


class Configuration(Base):
    def test_rc(self):
        source = text(CAMERA, 'init.q20.camera.rc')
        check_rc(source)
        self.refused(check_rc, [source], 0, 'chmod 0644', 'chmod 0666')
        self.refused(check_rc, [source], 0, 'chown cameraserver cameraserver', 'chown cameraserver camera')
        self.refused(check_rc, [source], 0, NODE, '/sys/class/leds/torch/limit_s', count=2)

    def test_sepolicy(self):
        args = [text(CAMERA, 'sepolicy', 'file_contexts'), text(CAMERA, 'sepolicy', 'q20_camera.te')]
        check_sepolicy(*args)
        self.refused(check_sepolicy, args, 0, REAL_NODE + ' ', '/sys/devices/platform/q20-torch/leds/torch(/.*)? ')
        self.refused(check_sepolicy, args, 1, 'allow hal_camera_default q20_sysfs_torch:file rw_file_perms;',
                     'allow hal_camera_default q20_sysfs_torch:file rw_file_perms;\n'
                     'allow hal_light_default q20_sysfs_torch:file rw_file_perms;')
        self.refused(check_sepolicy, args, 1, 'allow hal_camera_default sysfs_leds:lnk_file read;',
                     'allow hal_camera_default sysfs_leds:file rw_file_perms;')
        self.refused(check_sepolicy, args, 1, 'type q20_sysfs_torch, sysfs_type, fs_type;', 'type q20_sysfs_torch, fs_type;')

    def test_manifest(self):
        source = text(DEVICE, 'manifest_camera.xml')
        check_manifest(ET.fromstring(source))
        for old, new in (('<instance>legacy/0</instance>', '<instance>external/0</instance>'),
                         ('<version>2.4</version>', '<version>2.5</version>'),
                         ('<transport>hwbinder</transport>', '<transport>passthrough</transport>')):
            self.refused(lambda s: check_manifest(ET.fromstring(s)), [source], 0, old, new)

    def test_feature(self):
        source = text(CAMERA, 'q20-camera-flash.xml')
        check_feature(ET.fromstring(source.split('?>', 1)[1]))
        self.refused(lambda s: check_feature(ET.fromstring(s.split('?>', 1)[1])), [source], 0,
                     '<feature name="android.hardware.camera.flash" />',
                     '<feature name="android.hardware.camera.flash" />\n    <feature name="android.hardware.camera" />')

    def test_prop_and_build_file(self):
        args = [text(CAMERA, 'camera.prop'), text(CAMERA, 'Android.bp')]
        check_prop_and_bp(*args)
        self.refused(check_prop_and_bp, args, 0, 'ro.hardware.camera=q20', 'ro.hardware.camera=classic')
        self.refused(check_prop_and_bp, args, 1, '"-Werror",', '')

    def test_build_switches(self):
        args = [text(DEVICE, 'device.mk'), text(DEVICE, 'BoardConfig.mk'), text(DEVICE, '..', 'flavours.json')]
        check_build(*args)
        self.refused(check_build, args, 0, 'Q20_CAMERA_HAL ?= none\nendif', 'Q20_CAMERA_HAL ?= torch\nendif')
        self.refused(check_build, args, 1, 'Q20_CAMERA_HAL ?= none\nendif', 'Q20_CAMERA_HAL ?= torch\nendif')
        self.refused(check_build, args, 0, '    camera.q20\n', '    camera.default\n')
        self.refused(check_build, args, 2, '"Q20_CAMERA_HAL": "none",', '"Q20_CAMERA_HAL": "torch",')
        self.refused(check_build, args, 1, 'ifeq ($(Q20_CAMERA_HAL),torch)\nBOARD_VENDOR_SEPOLICY_DIRS',
                     'ifeq ($(Q20_CAMERA_HAL),torch)\nendif\nBOARD_VENDOR_SEPOLICY_DIRS')

    def test_boot_configurations(self):
        boot = os.path.join(ROOT, 'devices', 'classic', 'boot')
        args = [text(boot, 'development.json'), text(boot, 'default.json')]
        check_boot(*args)
        self.refused(check_boot, args, 0, ' q20_torch=on', '')
        self.refused(check_boot, args, 0, ' q20_torch=on', ' q20_torch=on q20_torch=off')
        self.refused(check_boot, args, 1, '"cmdline": "', '"cmdline": "q20_torch=on ')
        self.refused(check_boot, args, 0, 'q20_thermal=on ', '')


if __name__ == '__main__':
    unittest.main(verbosity=1, argv=sys.argv[:1] + sys.argv[1:])
