# ttd.ksy - the Unreal-NG time-travel session file (TTD schema 2), written by the engine.
#
# Written by core/src/debugger/ttd/engine/ttdcontainer.cpp (the container) and
# ttdsessionfile.cpp (the session in it); read by the same files and by the
# shared Python reader (tools/python/ttd/ttdlib/ttdcontainer.py, branches in
# ttdlib/session.py), which is the machine-checked reader
# (tools/verification/ttd-analyzer/tests/test_ttdcontainer.py against files
# the C++ writer produced, testdata/ttd/v2/). This file itself is checked by
# tools/verification/ttd-analyzer/scripts/check_ksy.py: the parser
# kaitai-struct-compiler generates from it reads every fixture in testdata/ttd
# and must agree with that reader and the C++ expectations. Design:
# docs/inprogress/2026-09-25-ttd-v2-migration/phase-4-session-file-tdd.md;
# branches: docs/inprogress/2026-11-08-ttd-branches/storage.md.
#
# Schema 1 (v1's files) is not read any more: v1 and its schema went with
# Phase 6 of the migration (2026-10-30); this file was engine/ttdsession.ksy
# until then.
#
# Layout:
#   header   magic "TTDD", schema 2, flags, size, CRC, UUID, creation time,
#            zstd version, stream table, the session's tables
#   records  32-byte header + payload each; grouped into parts, every part
#            closed by a part-end record (stream 0)
#   index    part table, stream totals, index extra (finished files only)
#   trailer  24 bytes at the end: index offset, size, CRC, magic "TTDX", CRC
#
# Integrity (owner decision 2026-10-04): CRC32C (Castagnoli) everywhere. The
# header CRC covers the whole header with the CRC field read as zero; a record
# header's CRC its first 28 bytes; a payload's CRC the payload as stored. A
# file without a valid trailer is read by scanning records ("TREC" sync); an
# incomplete last part is dropped; a damaged part makes it and the parts that
# depend on it unreachable.
#
# A record holds at most 1 GiB raw (kMaxRecordRaw). A larger payload of a
# stream S (the write journal of a long session, a holder stream) is stored as
# several records of S's chunked twin, stream S | 0x8000, declared in the
# header as ancillary with S's layout and the name "chunked-" + S's name: back
# to back in one part, consecutive sequence numbers, every record but the last
# flagged continued (bit 2). A reader joins them into S's one payload; a
# reader that does not know the twin skips it as an unknown ancillary stream
# and reads the file as one without S's payload (never a chunk as the whole).
# A run cut before its last record makes the part damaged.
#
# Payloads flagged compressed are zstd frames (the frame records its content
# size). Kaitai has no zstd process: the stream payload types below describe
# the bytes after decompression (`payload_*`), to be applied by the reader.
#
# A recording folder's segment file (P1.S10 seek format, 2026-11-23) also holds
# what a seek into it needs to read one stretch of its checkpoints instead of
# the file from its start: stream 2 (ancillary, `payload_piece_tables`), every
# piece's current version at each checkpoint that holds full reference tables,
# and a seek index in the index extra (`seek_index`), the places of each part's
# piece, checkpoint and table records. A saved or joined file has neither; a
# reader that ignores both reads the file as before.
#
# No compatibility promise before the release (owner decision 2026-10-03):
# the layout is amended in place, fixtures rewritten.

meta:
  id: ttd
  title: Unreal-NG time-travel session file (schema 2)
  file-extension: ttd
  endian: le
  license: GPL-3.0-or-later

seq:
  - id: header
    type: header
  - id: records
    type: record
    repeat: until
    repeat-until: _io.pos >= records_end
    doc: Every record up to the index (or to the end of an unfinished file)

instances:
  trailer:
    pos: _io.size - 24
    type: trailer
    doc: Valid only in a finished file (check magic and CRC)
  records_end:
    value: 'trailer.magic == [0x54, 0x54, 0x44, 0x58] ? trailer.index_offset : _io.size'
  index:
    pos: trailer.index_offset
    size: trailer.index_size
    type: index
    if: trailer.magic == [0x54, 0x54, 0x44, 0x58]

types:
  header:
    seq:
      - id: magic
        contents: 'TTDD'
      - id: schema_version
        type: u2
        valid: 2
      - id: flags
        type: u2
        doc: bit 0 converted from a schema-1 file (D31)
      - id: header_size
        type: u4
      - id: header_crc
        type: u4
      - id: uuid
        size: 16
      - id: created_micros
        type: u8
        doc: microseconds since 1970, UTC
      - id: zstd_version
        type: u4
      - id: reserved
        size: 20
      - id: stream_count
        type: u2
      - id: streams
        type: stream_desc
        repeat: expr
        repeat-expr: stream_count
      - id: session_tables_size
        type: u4
      - id: session_tables
        size: session_tables_size
        type: session_tables

  stream_desc:
    seq:
      - id: id
        type: u2
        doc: |
          0 container (part ends), 1 pieces, 2 piece tables (ancillary, a
          recording folder's segment files only: payload_piece_tables), 3
          checkpoints, 5 events,
          6 configuration, 7 write journal, 13 bus reads, 14 bus writes,
          15 bus vectors, 16 media (sector) reads; 0x0100-0x013F frame-boundary
          streams. The holder's streams (ancillary, opaque to the engine, written
          with the last part): 8 coverage, 12 bookmarks, 17 controller facts,
          18 branch state (payload_branch_state), 19 coverage-from (u8 x8: in a
          recording folder each pause's file holds a part of the coverage index,
          the blocks from this frame on; a reader joins the parts in file order,
          a later one replacing the blocks it repeats; absent: 8 is whole);
          9-11 and 20-0xFF free for it.
          Branches (ancillary, so a reader without them loads the trunk):
          0x0200 the branch table (payload_branch_table), 0x0200 + S (0x0201-0x023F)
          the twin of stream S for a branch's records (same layout, except the
          pieces: payload_branch_pieces), 0x0240-0x027F the twins of the
          frame-boundary streams; 0x0280-0x02FF reserved; 0x0300-0x03FF reserved
          (groups); 0x8000 + S the chunked twin of stream S (ancillary)
      - id: layout_version
        type: u2
      - id: kind
        type: u1
        doc: 0 required (a reader that does not know it refuses the file), 1 ancillary (skipped)
      - id: name_size
        type: u1
      - id: name
        type: str
        size: name_size
        encoding: UTF-8

  session_tables:
    seq:
      - id: version
        type: u2
        valid: 1
      - id: snapshot_interval
        type: u4
        doc: a full reference table every this many checkpoints (rebuilt on load, not stored)
      - id: region_count
        type: vlq
      - id: regions
        type: region
        repeat: expr
        repeat-expr: region_count.value
        doc: the memory regions; device-state regions follow from the devices
      - id: device_count
        type: vlq
      - id: devices
        type: device
        repeat: expr
        repeat-expr: device_count.value

  region:
    seq:
      - id: id
        type: u2
        doc: |
          TTDRegionId: a kind's memory (0x00-0x3FFF); a further instance of that kind 0x4000 + n x 0x100 + the
          kind's id (D23); device states from 0x8000 (one per device-table entry)
      - id: name
        type: str_vlq
      - id: owner_type
        type: u2
      - id: owner_instance
        type: str_vlq
      - id: pieces
        type: u4
        doc: 4 KB pieces
      - id: bytes
        type: u4
      - id: dirty_granularity
        type: u4
      - id: block_pieces
        type: u4

  device:
    seq:
      - id: type
        type: u2
      - id: instance
        type: str_vlq
      - id: legacy_id
        type: u1
        doc: |
          The device's PeripheralId (ttdserializable.h; frozen at 0-65: a device added after the freeze has
          0xFF here and only its type, D23). Every id keeps its number:
          0 TurboSound, 1 BetaDisk, 2 Tape, 3 Covox, 4 TSFM, 5 GeneralSound, 6 ScorpionProfROM, 7 KempstonMouse,
          8 AtmPaging, 9 ProfiPaging, 10 MoonSound, 11 GeneralSoundLightweight, 12 NeoGS, 13 Plus3Paging, 14 Upd765,
          15 EvoSdCard, 16 TsConfPaging, 17 AtaChannel, 18 Ds12887, 19 EvoPs2, 20 ZxNetUsb, 21 EvoTurboCache,
          22 EvoFontRam, 23 KempstonJoystick, 24 SerialPort, 25 SprinterPld, 26 Atm2Kbc, 27 MachineSerialPeer,
          28 SprinterVideoRam, 29 Z84C15, 30 SprinterFastRam, 31 SprinterInput, 32 SprinterCovoxBlaster,
          33 SprinterIsa, 34 SprinterPads, 35 Wd1793Context, 36 AtmIoBus, 37 Atm2IoEsp, 38 EvoMouse, 39 ZiFiLine,
          40 ZiFi, 41 CdDrive, 42 Vdac2Memory, 43 Vdac2, 44 ProfiXtKbc, 45 EthernetNics, 46 SlotSerial1,
          47 SlotSerial2, 48 SlotSerial1B, 49 SlotSerial2B, 50 Ppi8255, 51 Pit8253, 52 Usart8251, 53 Saa1099,
          54 Smuc, 55 EvoAvrVolatile, 56 KeyboardMatrix, 57 RzxPlayback, 58 MultiSound, 59 Sam2695, 60 MultiSoundGs,
          61 EvoFlash, 62 NextState, 63 NextSystemArea, 64 MachineSerialPeer2, 65 JoystickSerialPeer.
          The state each carries: the device's own SaveTtdState; the documentation of the former schema-1 blobs is in
          the git history of this file's predecessor (core/src/debugger/ttd/ttd.ksy before 2026-10-30).
      - id: layout_version
        type: u2
      - id: state_size
        type: u4
      - id: variable_size
        type: u1
      - id: firmware_fingerprint
        type: u8
      - id: restore_after_count
        type: vlq
      - id: restore_after
        type: device_key
        repeat: expr
        repeat-expr: restore_after_count.value
      - id: time_field_count
        type: vlq
      - id: time_fields
        type: time_field
        repeat: expr
        repeat-expr: time_field_count.value
      - id: runs_behind_cpu
        type: u1

  device_key:
    seq:
      - id: type
        type: u2
      - id: instance
        type: str_vlq

  time_field:
    seq:
      - id: offset
        type: u2
      - id: width
        type: u1

  record:
    seq:
      - id: sync
        contents: 'TREC'
      - id: stream_id
        type: u2
      - id: flags
        type: u2
        doc: |
          bit 0 payload zstd-compressed, bit 1 part-end record, bit 2 continued (a chunked twin's record
          whose payload goes on in the next record)
      - id: part_index
        type: u4
      - id: sequence
        type: u4
      - id: stored_size
        type: u4
      - id: raw_size
        type: u4
      - id: payload_crc
        type: u4
      - id: header_crc
        type: u4
      - id: payload
        size: stored_size
        type:
          switch-on: stream_id
          cases:
            0: part_end

  part_end:
    doc: Stream 0, never compressed
    seq:
      - id: first_frame
        type: u8
      - id: frame_count
        type: u4
      - id: branch
        type: u2
      - id: record_count
        type: u4
      - id: record_offsets
        type: u8
        repeat: expr
        repeat-expr: record_count
      - id: dependency_count
        type: vlq
      - id: dependency_deltas
        type: vlq
        repeat: expr
        repeat-expr: dependency_count.value
        doc: the earlier parts this one needs, ascending, each as the difference from the one before
      - id: extra_size
        type: vlq
      - id: extra
        size: extra_size.value
        doc: byte 0 bit 0 - a file starts here (the loader restarts version numbers and journal positions)

  index:
    seq:
      - id: version
        type: u2
        valid: 1
      - id: part_count
        type: u4
      - id: parts
        type: index_part
        repeat: expr
        repeat-expr: part_count
      - id: stream_count
        type: u2
      - id: streams
        type: index_stream
        repeat: expr
        repeat-expr: stream_count
      - id: extra_size
        type: u4
      - id: extra
        size: extra_size
        type: index_extra

  index_extra:
    doc: |
      The session layer's index data: empty, or a recording folder's segment
      file's seek index (its first byte is 0x53)
    instances:
      first:
        pos: 0
        type: u1
        if: _io.size > 0
      seek:
        pos: 0
        type: seek_index
        if: _io.size > 10 and first == 0x53

  seek_index:
    doc: |
      The index extra of a recording folder's segment file: where each part's
      piece, checkpoint and piece-table records lie, so a read back of one
      checkpoint reads the parts it needs (TTDSessionFile::ReadSegmentWindow).
      index_offset is the offset of the container's index in the file it was
      written for: in a copy whose records moved it differs from the trailer's,
      and the seek index is ignored (the file is read from its start).
    seq:
      - id: magic
        contents: [0x53]
      - id: version
        type: u1
        valid: 1
      - id: index_offset
        type: u8
      - id: line
        type: vlq
        doc: the line the file's parts hold (part_end.branch; 0 the trunk)
      - id: part_count
        type: vlq
      - id: parts
        type: seek_part
        repeat: expr
        repeat-expr: part_count.value

  seek_part:
    doc: One part of the file, in part order. An offset of 0 - the part has no such record
    seq:
      - id: pieces_offset
        type: vlq
        doc: of the record header of the part's stream 1 (0x0201 in a branch's file) record
      - id: pieces_stored
        type: vlq
        doc: its stored payload size
      - id: checkpoints_offset
        type: vlq
      - id: checkpoints_stored
        type: vlq
      - id: tables_offset
        type: vlq
        doc: of the part's stream 2 (0x0202) record
      - id: tables_stored
        type: vlq
      - id: first_item
        type: vlq
        doc: the number in the file of the first version of the part's piece record
      - id: items
        type: vlq
        doc: the versions its piece record holds
      - id: first_frame
        type: vlq
      - id: table_count
        type: vlq
      - id: table_frame_deltas
        type: vlq
        repeat: expr
        repeat-expr: table_count.value
        doc: |
          the frames of the checkpoints the part's table record holds a table of,
          ascending: the first as the difference from first_frame, each next one
          from the one before

  index_part:
    seq:
      - id: part_end_offset
        type: u8
      - id: first_frame
        type: u8
      - id: frame_count
        type: u4
      - id: branch
        type: u2

  index_stream:
    seq:
      - id: id
        type: u2
      - id: records
        type: u8
      - id: stored_bytes
        type: u8
      - id: raw_bytes
        type: u8

  trailer:
    seq:
      - id: index_offset
        type: u8
      - id: index_size
        type: u4
      - id: index_crc
        type: u4
      - id: magic
        size: 4
      - id: trailer_crc
        type: u4
        doc: CRC32C of the first 20 bytes

  # --- Stream payloads, after decompression ---------------------------------

  payload_pieces:
    doc: |
      Stream 1: the piece versions this part introduces, in the order its
      checkpoints' changes name them. Versions are numbered from the file's
      start (from each part flagged as a file start in a joined file).
    seq:
      - id: versions
        type: piece_version
        repeat: eos

  piece_version:
    seq:
      - id: encoding
        type: u1
        doc: |
          0 full (a zstd frame of the 4 KB), 1 xor (a zstd frame of the XOR
          with the base), 2 zero (no payload), 3 ranges (the XOR's non-zero
          runs: u2 offset, u1 length, bytes; applied by XOR)
      - id: depth
        type: vlq
      - id: base_plus_one
        type: vlq
        doc: the version a difference applies to (its number + 1; 0 none)
      - id: content_crc
        type: u4
        doc: CRC32C of the decoded 4 KB
      - id: payload_size
        type: vlq
      - id: payload
        size: payload_size.value

  payload_piece_tables:
    doc: |
      Stream 2 (0x0202 in a branch's file), in a recording folder's segment
      files: for each checkpoint of the part that holds a full reference table
      of every region (a segment's first, a branch's fork copy, every
      checkpoint whose number in the session is a multiple of the header's
      snapshot interval), the version every piece has after that checkpoint's
      changes. A read back of a later checkpoint starts from the nearest table
      and needs none of the checkpoints before it.
    seq:
      - id: count
        type: vlq
      - id: tables
        type: piece_table
        repeat: expr
        repeat-expr: count.value

  piece_table:
    seq:
      - id: checkpoint
        type: vlq
        doc: the checkpoint's place in the part's checkpoint record (0 its first)
      - id: region_count
        type: vlq
      - id: regions
        type: piece_table_region
        repeat: expr
        repeat-expr: region_count.value

  piece_table_region:
    seq:
      - id: region
        type: vlq
      - id: piece_count
        type: vlq
      - id: versions_plus_one
        type: vlq
        repeat: expr
        repeat-expr: piece_count.value
        doc: |
          per piece of the region, in order: the number in the file of its
          current version + 1 (numbered as stream 1's versions are, from the
          file's start); 0 - the piece has no version yet

  payload_branch_pieces:
    doc: |
      Stream 0x0201 (a branch's pieces, TTD branches storage.md §3.3): as
      stream 1, but a version may build on an ancestor's, so its base names
      the line first. Versions are numbered per line from its first part (and
      again at each part flagged as a file start)
    seq:
      - id: versions
        type: branch_piece_version
        repeat: eos

  branch_piece_version:
    seq:
      - id: encoding
        type: u1
        doc: as piece_version
      - id: depth
        type: vlq
      - id: base_line_plus_one
        type: vlq
        doc: the local id of the line holding the base + 1 (this line or an ancestor); 0 none
      - id: base_number
        type: vlq
        if: base_line_plus_one.value != 0
        doc: the base's number in that line
      - id: content_crc
        type: u4
      - id: payload_size
        type: vlq
      - id: payload
        size: payload_size.value

  payload_branch_table:
    doc: |
      Stream 0x0200, in the first part of a branch (part_end.branch = the
      branch): its creation. A session file holds create records only; the
      folder index branches.tdx (a container of its own, stream 0x0200
      "branch-index") also has source, delete, segment and meta records
      (tools/python/ttd/ttdlib/folder.py); meta (kind 5: u1 flags, bit 0
      the trunk's, then a branch_record) is also all a loaded file's
      sidecar "<file>.meta" holds (TTD branches storage.md §5.2)
    seq:
      - id: kind
        type: u1
        valid: 1
        doc: 1 create
      - id: line
        type: vlq
        doc: the branch's local id in the file (dense, the trunk 0)
      - id: parent
        type: vlq
        doc: the parent's local id
      - id: fork_frame
        type: vlq
      - id: fork_t
        type: vlq
        doc: T-state in the fork frame
      - id: meta_size
        type: vlq
      - id: meta
        size: meta_size.value
        type: branch_record
        if: meta_size.value > 0
        doc: the controller's record of the branch (empty when the engine saved without a controller)

  branch_record:
    doc: The controller's branch record (WriteBranchRecord, ttdcontrollersessionfile.cpp)
    seq:
      - id: version
        type: u1
        valid: 1
      - id: guid
        size: 16
      - id: name
        type: str_vlq
      - id: created_micros
        type: u8
        doc: host time, microseconds since 1970, UTC
      - id: created_by
        type: str_vlq
      - id: run
        type: str_vlq
      - id: reason
        type: str_vlq
      - id: tag_count
        type: vlq
      - id: tags
        type: str_vlq
        repeat: expr
        repeat-expr: tag_count.value
      - id: note
        type: str_vlq
      - id: pinned
        type: u1
      - id: end_frame
        type: vlq
      - id: end_t
        type: vlq
      - id: color_plus_one
        type: vlq
        if: not _io.eof
        doc: >-
          optional (2026-12-04, the version stays 1): the color + 1, an index 0..31 into the bookmarks' tag palette;
          0 or absent = none

  payload_branch_state:
    doc: Stream 18 (holder, with branches; since 2026-12-04 also one line with an edited trunk)
    seq:
      - id: version
        type: u1
        valid: 1
      - id: active_line
        type: vlq
        doc: the local id of the branch active at save
      - id: trunk
        type: branch_record

  payload_checkpoints:
    doc: Stream 3
    seq:
      - id: count
        type: vlq
      - id: checkpoints
        type: checkpoint
        repeat: expr
        repeat-expr: count.value

  checkpoint:
    seq:
      - id: frame_delta
        type: vlq
        doc: from the previous checkpoint of the part (the first from 0)
      - id: flags
        type: u1
        doc: bit 0 baseline - a segment starts here, every piece stored whole (D41)
      - id: start
        type: u8
        doc: the frame's start in machine time
      - id: cpu
        size: 48
        doc: TTDCpuState (ttdcheckpoint.h)
      - id: chipset
        size: 120
        doc: TTDChipsetState (ttdcheckpoint.h)
      - id: unclaimed_count
        type: vlq
      - id: unclaimed_devices
        size: unclaimed_count.value
      - id: bus_read_cursor
        type: vlq
        doc: positions in the file's journals, from its first record
      - id: bus_write_cursor
        type: vlq
      - id: media_read_cursor
        type: vlq
      - id: bus_vector_cursor
        type: vlq
      - id: region_count
        type: vlq
      - id: regions
        type: region_changes
        repeat: expr
        repeat-expr: region_count.value

  region_changes:
    doc: Each listed piece takes the next version of the part's stream 1
    seq:
      - id: region
        type: vlq
      - id: count
        type: vlq
      - id: pieces
        type: vlq
        repeat: expr
        repeat-expr: count.value

  payload_events:
    doc: Stream 5
    seq:
      - id: count
        type: vlq
      - id: events
        type: event
        repeat: expr
        repeat-expr: count.value

  event:
    seq:
      - id: time_delta
        type: vlq
        doc: machine time from the previous event of the part
      - id: kind
        type: u2
        doc: TTDEventKind (engine/ttdeventlog.h)
      - id: cpu
        type: u2
      - id: args
        size: 16
      - id: payload_size_plus_one
        type: vlq
      - id: payload
        size: 'payload_size_plus_one.value == 0 ? 0 : payload_size_plus_one.value - 1'

  payload_ports:
    doc: |
      Streams 13-15 (IN, OUT, interrupt vectors), as columns. A time is the
      delta from the previous record of the same frame, or the time itself on
      a new frame
    seq:
      - id: count
        type: vlq
      - id: times
        type: port_time
        repeat: expr
        repeat-expr: count.value
      - id: ports
        type: u2
        repeat: expr
        repeat-expr: count.value
      - id: pcs
        type: u2
        repeat: expr
        repeat-expr: count.value
      - id: values
        type: u1
        repeat: expr
        repeat-expr: count.value

  port_time:
    seq:
      - id: frame_delta
        type: vlq
      - id: time
        type: vlq

  payload_media_reads:
    doc: Stream 16
    seq:
      - id: count
        type: vlq
      - id: reads
        type: media_read
        repeat: expr
        repeat-expr: count.value

  media_read:
    seq:
      - id: frame
        type: u8
      - id: t_in_frame
        type: u4
      - id: slot
        type: str_vlq
      - id: lba
        type: u8
      - id: size
        type: vlq
      - id: bytes
        size: size.value

  payload_configuration:
    doc: Stream 6
    seq:
      - id: entry_count
        type: vlq
      - id: entries
        type: config_entry
        repeat: expr
        repeat-expr: entry_count.value
      - id: media_change_count
        type: vlq
      - id: media_changes
        type: media_change
        repeat: expr
        repeat-expr: media_change_count.value

  config_entry:
    seq:
      - id: frame
        type: u8
      - id: field_count
        type: vlq
      - id: fields
        type: config_field
        repeat: expr
        repeat-expr: field_count.value

  config_field:
    seq:
      - id: name
        type: str_vlq
      - id: value
        type: u8
      - id: affects_restore
        type: u1

  media_change:
    seq:
      - id: slot
        type: str_vlq
      - id: format
        type: str_vlq
      - id: has_versions
        type: u1
      - id: checkpoint
        type: vlq
      - id: content_id
        type: u8
      - id: version
        type: u8

  payload_frame_stream:
    doc: |
      Streams 0x0100-0x013F (ancillary, D19): the copies a frame-boundary
      stream took in the part's frames. Each is the XOR with the stream's
      previous copy in the file, zstd-compressed; a full copy at least every 50
      frames, on a size change and at the file's start. Stream 0x0100 is the
      screenshot: u2 width, u2 height, u1 video mode, then the framebuffer (RGBA)
    seq:
      - id: count
        type: vlq
      - id: copies
        type: frame_copy
        repeat: expr
        repeat-expr: count.value

  frame_copy:
    seq:
      - id: frame_delta
        type: vlq
        doc: from the part's first frame
      - id: kind
        type: u1
        doc: 0 full, 1 the XOR with the previous copy
      - id: raw_size
        type: vlq
      - id: packed_size
        type: vlq
      - id: packed
        size: packed_size.value
        doc: a zstd frame of raw_size bytes

  payload_write_journal:
    doc: |
      Stream 7 (ancillary, D40): the records in blocks of 2,048 in v1's
      column layout (EncodeWriteBlock, ttdwritejournal.cpp), then the
      segments the journal covers. A saved session holds it whole with its
      last part. A recording folder's file (since 2026-11-21) holds it with
      every part: that part's own records, a write at machine time t
      belonging to the part whose (first checkpoint's start, next part's
      start] holds t (the line's first part from the line's start, the part
      at the session's end up to its end), and the segments clipped to that
      range; a reader appends the parts' records in order and joins their
      segments. Older folder files held it whole with the part a stop or a
      pause for browsing finished
    seq:
      - id: record_count
        type: vlq
      - id: blocks
        type: write_block
        repeat: expr
        repeat-expr: '(record_count.value + 2047) / 2048'
      - id: segment_count
        type: vlq
      - id: segments
        type: write_segment
        repeat: expr
        repeat-expr: segment_count.value

  write_block:
    doc: |
      Columns (EncodeWriteBlock): varint size of the time column, varint
      first globalT, the varint time deltas, then per record u2 addresses,
      u2 PCs, u1 values, u1 pages (low 8 bits), the I/O bits (1 bit per
      record, LSB first) and - only in a block that has a page above 255 -
      the page-high bits in the same layout: bit 8 of the page, set for a
      virtual page of another memory space (0x110-0x11F the Sprinter's video
      RAM, 0x120-0x12F its fast RAM; the address holds the offset in that
      page). A block without the column has RAM pages only (all older ones).
      After it, only in a block that has such a record, the flip bits in the
      same layout (the page-high column is then written, zeros if none): the
      byte sits at (address & 0x3FFF) ^ 0x2000 of its page - the Next's MMU
      maps an odd 8K page into an even slot or the reverse (2026-11-03)
    seq:
      - id: size
        type: vlq
      - id: columns
        size: size.value

  write_segment:
    doc: A span (from, to] of globalT the journal covers (TTDJournalSegment)
    seq:
      - id: from_time
        type: u8
        doc: '`from` in C++; renamed: `from` is a keyword in Python and other targets'
      - id: to_time
        type: u8

  # --- Basics ------------------------------------------------------------------

  vlq:
    doc: LEB128 unsigned (7 bits per byte, low first, bit 7 = more)
    seq:
      - id: groups
        type: u1
        repeat: until
        repeat-until: (_ & 0x80) == 0
    instances:
      value:
        value: >-
          (groups[0] & 0x7f)
          + (groups.size > 1 ? (groups[1] & 0x7f) << 7 : 0)
          + (groups.size > 2 ? (groups[2] & 0x7f) << 14 : 0)
          + (groups.size > 3 ? (groups[3] & 0x7f) << 21 : 0)
          + (groups.size > 4 ? (groups[4] & 0x7f) << 28 : 0)
          + (groups.size > 5 ? (groups[5] & 0x7f) << 35 : 0)
          + (groups.size > 6 ? (groups[6] & 0x7f) << 42 : 0)
          + (groups.size > 7 ? (groups[7] & 0x7f) << 49 : 0)
          + (groups.size > 8 ? (groups[8] & 0x7f) << 56 : 0)

  str_vlq:
    seq:
      - id: size
        type: vlq
      - id: value
        type: str
        size: size.value
        encoding: UTF-8
