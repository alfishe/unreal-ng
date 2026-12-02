#!/usr/bin/env python3
"""manage_symbols source-level debug info (phase1-debuginfo-plan.md): an SLD loads with its listing beside it; the
line at an address names its page, column and macro origin; a line whose bytes in memory are not the build's is
STALE, and listing_status counts the bytes that differ"""

import os
import sys

from mcplib import expect, main

FIXTURE = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..', '..', 'core', 'src', '3rdparty',
                                       'unreal-asm', 'testdata', 'debuginfo', 'sjasmplus'))
# main.lst: ret / di / ld a,2 / out (254),a / call helper / jr .loop at #8000 (page 2)
BUILD_8000 = 'C9 F3 3E 02 D3 FE CD 00 80 18 FE'


def test_sld_with_listing_pages_columns_macro_and_stale(s):
    r = s.call('manage_symbols', {'action': 'load_listing', 'path': os.path.join(FIXTURE, 'main.sld')})
    expect('main.lst' in r.text and 'SLD pages + listing bytes' in r.text, 'the listing beside the SLD read too', r.text)
    expect('bytes vs memory' in r.text, 'the byte check in the text', r.text)

    # Page 2 is at #8000 after reset: the build written there matches
    s.call('memory_access', {'action': 'write', 'address': '0x8000', 'hex': BUILD_8000})
    r = s.call('manage_symbols', {'action': 'source_at', 'address': '0x8004', 'context': 1})
    expect('main.asm:9' in r.text and 'page 2' in r.text, 'the line and its page', r.text)
    expect('(macro inc.asm:4)' in r.text, 'where the macro instruction is defined', r.text)
    expect('STALE' not in r.text, 'the build is in memory', r.text)

    # Overwrite "out (254),a": that line is stale, the status counts it
    s.call('memory_access', {'action': 'write', 'address': '0x8004', 'hex': '00 00'})
    r = s.call('manage_symbols', {'action': 'source_at', 'address': '0x8004'})
    expect('STALE' in r.text, 'the overwritten line is marked', r.text)
    r = s.call('manage_symbols', {'action': 'listing_status'})
    expect('main.sld' in r.text and 'differ (stale' in r.text, 'the status counts the differing bytes', r.text)


def test_missing_file_is_an_error(s):
    r = s.call('manage_symbols', {'action': 'load_listing', 'path': os.path.join(FIXTURE, 'nope.sld')}, ok=False)
    expect(r.is_error and 'file not found' in r.text, 'refused with the reason', r.text)


if __name__ == '__main__':
    sys.exit(main(globals()))
