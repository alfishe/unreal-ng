#!/usr/bin/env python3
"""Does llvm-cov's "N functions have mismatched data" lose a function? (Linux: objcopy, llvm-profdata, llvm-cov)

    tools/coverage/mismatch_check.py cmake-build-coverage/bin/core-tests scratch/coverage/profiles/core-tests.profdata

Reads the binary's coverage records (__llvm_covfun: name MD5, data size, structural hash), names them from the
profile's functions (their MD5), and lists every record whose function the profile has but llvm-cov's export leaves
out: a function that ran and would read as not run. None: the warned records are extra copies of functions llvm-cov
reads through another record. Exit status 0: none lost. docs/testing/coverage.md.
"""
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile


def tool(name):
    for candidate in (name, name + '-18', name + '-19', name + '-20'):
        if shutil.which(candidate):
            return candidate
    sys.exit('mismatch_check.py: %s is needed' % name)


def md5_ref(name):
    return struct.unpack('<Q', hashlib.md5(name.encode()).digest()[:8])[0]


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    binary, profdata = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory(dir=os.path.dirname(os.path.abspath(profdata))) as tmp:
        section = os.path.join(tmp, 'covfun')
        subprocess.run(['objcopy', '--dump-section', '__llvm_covfun=' + section, binary, os.path.join(tmp, 'copy')],
                       check=True)
        data = open(section, 'rb').read()
    records = {}  # name MD5 -> structural hashes
    at = 0
    while at + 28 <= len(data):
        name_ref, size, func_hash, _ = struct.unpack_from('<QIQQ', data, at)
        records.setdefault(name_ref, set()).add(func_hash)
        at = (at + 28 + size + 7) & ~7  # records are 8-aligned
    names = {}
    listing = subprocess.run([tool('llvm-profdata'), 'show', '--all-functions', profdata], capture_output=True,
                             text=True, check=True).stdout
    for line in listing.splitlines():
        if line.startswith('  ') and not line.startswith('   ') and line.endswith(':'):
            names[md5_ref(line[2:-1])] = line[2:-1]
    export = subprocess.run([tool('llvm-cov'), 'export', '-skip-expansions', '-instr-profile=' + profdata, binary],
                            capture_output=True, text=True, check=True)
    exported = {f['name'] for f in json.loads(export.stdout)['data'][0]['functions']}
    lost = sorted(names[k] for k, hashes in records.items() if k in names and names[k] not in exported and hashes - {0})
    warning = next((l for l in export.stderr.splitlines() if 'mismatched' in l), 'no mismatch warning')
    print('%s: %d records of %d functions; %s; functions that ran but are not in the export: %d' % (
        os.path.basename(binary), sum(len(h) for h in records.values()), len(records), warning.strip(), len(lost)))
    for name in lost:
        print('  ' + name)
    return 1 if lost else 0


if __name__ == '__main__':
    sys.exit(main())
