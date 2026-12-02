#!/usr/bin/env python3
"""Writes the PkgTool project (pkg.gp4) for the staged PKG folder.

  mkgp4.py <content id> <stage dir> <out.gp4> <file> [<file> ...]

Every file (path relative to the stage dir) is listed, and every folder they
are in goes into <rootdir> (create-gp4 leaves custom folders out of it, and
PkgTool then fails)."""
import sys, os, datetime
from xml.sax.saxutils import quoteattr

content_id, stage, out = sys.argv[1], sys.argv[2], sys.argv[3]
files = sys.argv[4:]
for f in files:
    if not os.path.isfile(os.path.join(stage, f)):
        sys.exit('mkgp4: missing %s' % f)

tree = {}
for f in files:
    node = tree
    for part in f.split('/')[:-1]:
        node = node.setdefault(part, {})

def dirs(node, indent):
    out = []
    for name in sorted(node):
        if node[name]:
            out.append('%s<dir targ_name=%s>' % (indent, quoteattr(name)))
            out += dirs(node[name], indent + '\t')
            out.append('%s</dir>' % indent)
        else:
            out.append('%s<dir targ_name=%s />' % (indent, quoteattr(name)))
    return out

ts = datetime.datetime.now().strftime('%Y-%m-%d %H:%M:%S')
lines = [
    '<?xml version="1.0"?>',
    '<psproject xmlns:xsd="http://www.w3.org/2001/XMLSchema" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" fmt="gp4" version="1000">',
    '\t<volume>',
    '\t\t<volume_type>pkg_ps4_app</volume_type>',
    '\t\t<volume_id>PS4VOLUME</volume_id>',
    '\t\t<volume_ts>%s</volume_ts>' % ts,
    '\t\t<package content_id="%s" passcode="00000000000000000000000000000000"' % content_id,
    '\t\t\tstorage_type="digital50" app_type="full" />',
    '\t\t<chunk_info chunk_count="1" scenario_count="1">',
    '\t\t\t<chunks>',
    '\t\t\t\t<chunk id="0" layer_no="0" label="Chunk #0" />',
    '\t\t\t</chunks>',
    '\t\t\t<scenarios default_id="0">',
    '\t\t\t\t<scenario id="0" type="sp" initial_chunk_count="1" label="Scenario #0">0</scenario>',
    '\t\t\t</scenarios>',
    '\t\t</chunk_info>',
    '\t</volume>',
    '\t<files img_no="0">',
]
for f in files:
    lines.append('\t\t<file targ_path=%s orig_path=%s />' % (quoteattr(f), quoteattr(f)))
lines.append('\t</files>')
lines.append('\t<rootdir>')
lines += dirs(tree, '\t\t')
lines.append('\t</rootdir>')
lines.append('</psproject>')
with open(out, 'w') as fp:
    fp.write('\n'.join(lines) + '\n')
