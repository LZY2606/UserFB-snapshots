'''
Tests the ULog class
'''

import os
import inspect
import unittest
import tempfile
import struct
from io import BytesIO

from ddt import ddt, data
import numpy as np

import pyulog

TEST_PATH = os.path.dirname(os.path.abspath(
    inspect.getfile(inspect.currentframe())))

@ddt
class TestULog(unittest.TestCase):
    '''
    Tests the ULog class
    '''

    @data('sample')
    def test_comparison(self, base_name):
        '''
        Test that the custom comparison method works as expected.
        '''
        ulog_file_name = os.path.join(TEST_PATH, base_name + '.ulg')
        ulog1 = pyulog.ULog(ulog_file_name)
        ulog2 = pyulog.ULog(ulog_file_name)
        assert ulog1 == ulog2
        assert ulog1 is not ulog2

        # make them different in arbitrary field
        ulog1.data_list[0].data['timestamp'][0] += 1
        assert ulog1 != ulog2


    @data('sample',
          'sample_appended',
          'sample_appended_multiple',
          'sample_logging_tagged_and_default_params')
    def test_write_ulog(self, base_name):
        '''
        Test that the write_ulog method successfully replicates all relevant data.
        '''
        with tempfile.TemporaryDirectory() as tmpdirname:
            ulog_file_name = os.path.join(TEST_PATH, base_name + '.ulg')
            written_ulog_file_name = os.path.join(tmpdirname, base_name + '_copy.ulg')

            original = pyulog.ULog(ulog_file_name)
            original.write_ulog(written_ulog_file_name)
            copied = pyulog.ULog(written_ulog_file_name)

        # Some fields are not copied but dropped, so we cheat by modifying the original
        original._sync_seq_cnt = 0  # pylint: disable=protected-access
        original._appended_offsets = []  # pylint: disable=protected-access
        original._incompat_flags[0] &= 0xFE  # pylint: disable=protected-access

        assert copied == original

    @data('sample')
    def test_write_ulog_memory(self, base_name):
        '''
        Test that the write_ulog method can write bytes to memory.
        '''
        ulog_file_name = os.path.join(TEST_PATH, base_name + '.ulg')
        original = pyulog.ULog(ulog_file_name)
        with BytesIO() as bytes_handle:
            original.write_ulog(bytes_handle)
            bytes_handle.seek(0)
            copied = pyulog.ULog(bytes_handle)

        for original_key, original_value in original.__dict__.items():
            copied_value = getattr(copied, original_key)
            if original_key == '_sync_seq_cnt':
                # Sync messages are counted on parse, but otherwise dropped, so
                # we don't rewrite them
                assert copied_value == 0
            elif original_key == '_appended_offsets':
                # Abruptly ended messages just before offsets are dropped, so
                # we don't rewrite appended offsets
                assert copied_value == []
            elif original_key == '_incompat_flags':
                # Same reasoning on incompat_flags[0] as for '_appended_offsets'
                assert copied_value[0] == original_value[0] & 0xFE # pylint: disable=unsubscriptable-object
                assert copied_value[1:] == original_value[1:] # pylint: disable=unsubscriptable-object
            else:
                assert copied_value == original_value

    def test_data_in_appended_section(self):
        '''
        Test that data messages after an appended data offset are read with
        the subscriptions from before it.
        '''
        def message(msg_type, payload):
            return struct.pack('<HB', len(payload), ord(msg_type)) + payload

        def data_msg(timestamp, x):
            return message('D', struct.pack('<HQB', 1, timestamp, x))

        def build(appended_offset):
            flag_bits = bytes(8) + b'\x01' + bytes(7) + struct.pack('<QQQ', appended_offset, 0, 0)
            return self._build_ulog(
                ('B', flag_bits),
                ('F', b'app:uint64_t timestamp;uint8_t x;'),
                ('A', struct.pack('<BH', 0, 1) + b'app')).getvalue() + data_msg(1, 10)

        # the log is cut inside a message, and the appended data starts after the cut
        cut_message = data_msg(2, 0)[:7]
        appended_offset = len(build(0)) + len(cut_message)
        content = build(appended_offset) + cut_message + data_msg(3, 30)

        ulog = pyulog.ULog(BytesIO(content))
        assert not ulog.file_corruption
        dataset = ulog.get_dataset('app')
        np.testing.assert_array_equal(dataset.data['timestamp'], [1, 3])
        np.testing.assert_array_equal(dataset.data['x'], [10, 30])

    @staticmethod
    def _build_ulog(*messages):
        '''
        Build a minimal ULog file in memory from (msg_type, payload) tuples.
        '''
        content = pyulog.ULog.HEADER_BYTES + b'\x01' + struct.pack('<Q', 0)
        for msg_type, payload in messages:
            content += struct.pack('<HB', len(payload), ord(msg_type)) + payload
        return BytesIO(content)

    def test_invalid_header(self):
        '''
        Test that a file with an invalid header raises a ULogException.
        '''
        for content in [b'ULog', b'\x00' * 16]:
            with self.assertRaises(pyulog.ULogException):
                pyulog.ULog(BytesIO(content))

    @data(b'\x02' + bytes(7), # unknown flag in the first byte
          b'\x00\x01' + bytes(6)) # any flag in the other bytes
    def test_unknown_incompat_flag(self, incompat_flags):
        '''
        Test that an unknown incompatible flag raises a ULogIncompatibleFlagException.
        '''
        flag_bits = bytes(8) + incompat_flags + bytes(3 * 8)
        with self.assertRaises(pyulog.ULogIncompatibleFlagException):
            pyulog.ULog(self._build_ulog(('B', flag_bits)))

    def test_corrupt_definitions(self):
        '''
        Test that malformed definitions are flagged as file corruption instead of raising.
        '''
        invalid_array_size = b'foo:uint8_t[x] a;'
        bogus_appended_offset = bytes(8) + b'\x01' + bytes(7) + struct.pack('<QQQ', 1 << 63, 0, 0)
        for msg_type, payload in [('F', invalid_array_size), ('B', bogus_appended_offset)]:
            ulog = pyulog.ULog(self._build_ulog((msg_type, payload)))
            assert ulog.file_corruption

    def test_trailing_padding_in_data(self):
        '''
        Test that data is read with or without its trailing padding field,
        and that longer data is flagged as corruption.
        '''
        fmt = ('F', b'pad:uint64_t timestamp;uint8_t x;uint8_t[7] _padding0;')
        add = ('A', struct.pack('<BH', 0, 1) + b'pad')

        def data_msg(timestamp, x, padding=b''):
            return ('D', struct.pack('<HQB', 1, timestamp, x) + padding)

        ulog = pyulog.ULog(self._build_ulog(
            fmt, add, data_msg(1, 10), data_msg(2, 20, bytes(7))))
        assert not ulog.file_corruption
        dataset = ulog.get_dataset('pad')
        np.testing.assert_array_equal(dataset.data['timestamp'], [1, 2])
        np.testing.assert_array_equal(dataset.data['x'], [10, 20])
        assert not any(name.startswith('_padding') for name in dataset.data)

        ulog = pyulog.ULog(self._build_ulog(fmt, add, data_msg(1, 10, bytes(8))))
        assert ulog.file_corruption

    def test_short_read_in_definitions(self):
        '''
        Test that a length field larger than the remaining file is flagged as
        corruption instead of seeking backwards past the start.
        '''
        for msg_type, msg_size in ((0, 100), (ord('L'), 1000), (ord('K'), 0xFFFF),
                                   (ord('C'), 100), (0x7F, 20000)):
            content = pyulog.ULog.HEADER_BYTES + b'\x01' + struct.pack('<Q', 0)
            content += struct.pack('<HB', msg_size, msg_type)  # header only
            assert pyulog.ULog(BytesIO(content)).file_corruption

            # a real file raises OSError from seek() without the fix
            with tempfile.TemporaryDirectory() as tmpdir:
                path = os.path.join(tmpdir, 'bogus.ulg')
                with open(path, 'wb') as log_file:
                    log_file.write(content)
                assert pyulog.ULog(path).file_corruption

    def test_strict_string_parsing(self):
        '''
        Test that string parsing errors still raise with disable_str_exceptions=False,
        both for an info message (definitions) and a logged string (data section).
        '''
        info = bytes([10]) + b'char[2] ab' + b'\xff\xfe'
        logged_string = b'6' + bytes(8) + b'\xff\xfe'
        for msg_type, payload in [('I', info), ('L', logged_string)]:
            with self.assertRaises(UnicodeDecodeError):
                pyulog.ULog(self._build_ulog((msg_type, payload)), disable_str_exceptions=False)
            assert not pyulog.ULog(self._build_ulog((msg_type, payload))).file_corruption


class _CountingBytesIO(BytesIO):
    ''' BytesIO that counts the total number of bytes handed to read(). '''
    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.bytes_read = 0

    def read(self, size=-1):
        chunk = super().read(size)
        self.bytes_read += len(chunk)
        return chunk


class TestCorruptLogs(unittest.TestCase):
    '''
    Tests for graceful handling of corrupt logs: invalid format definitions
    are skipped and flagged, damaged messages are recovered from the next
    valid position, and nothing ever raises a non-ULogException or hangs.
    '''

    @staticmethod
    def _message(msg_type, payload):
        return struct.pack('<HB', len(payload), ord(msg_type)) + payload

    def _data_msg(self, msg_id, timestamp, payload=b''):
        return self._message('D', struct.pack('<HQ', msg_id, timestamp) + payload)

    def _build(self, *messages):
        content = pyulog.ULog.HEADER_BYTES + b'\x01' + struct.pack('<Q', 0)
        for msg_type, payload in messages:
            content += self._message(msg_type, payload)
        return content

    def test_self_referencing_format_is_skipped(self):
        ''' A format referencing itself must not recurse; the topic is
        dropped, the log is flagged, and every other topic is kept. '''
        good = ('F', b'good:uint64_t timestamp;uint8_t x;')
        cyclic = ('F', b'loop:uint64_t timestamp;loop x;')
        add_good = ('A', struct.pack('<BH', 0, 1) + b'good')
        add_loop = ('A', struct.pack('<BH', 0, 2) + b'loop')
        rows = [('D', struct.pack('<HQB', 1, t, t & 0xFF)) for t in range(10)]
        logged = ('L', b'5' + struct.pack('<Q', 5) + b'kept')
        ulog = pyulog.ULog(BytesIO(self._build(
            good, cyclic, add_good, add_loop, logged, *rows)))
        assert ulog.file_corruption
        assert [d.name for d in ulog.data_list] == ['good']
        np.testing.assert_array_equal(
            ulog.get_dataset('good').data['timestamp'], np.arange(10))
        assert len(ulog.logged_messages) == 1

    def test_mutual_format_cycle_is_skipped(self):
        ''' A cycle spread over several formats is rejected as well. '''
        content = self._build(
            ('F', b'a:b x;'),
            ('F', b'b:a y;'),
            ('A', struct.pack('<BH', 0, 1) + b'a'))
        ulog = pyulog.ULog(BytesIO(content))
        assert ulog.file_corruption
        assert not ulog.data_list
        # the format definitions themselves remain available for inspection
        assert set(ulog.message_formats) == {'a', 'b'}

    def test_missing_format_reference_is_skipped(self):
        ''' A subscription whose format references an unknown type is dropped. '''
        content = self._build(
            ('F', b'top:uint64_t timestamp;missing x;'),
            ('A', struct.pack('<BH', 0, 1) + b'top'))
        ulog = pyulog.ULog(BytesIO(content))
        assert ulog.file_corruption
        assert not ulog.data_list

    def test_oversized_record_is_skipped(self):
        ''' A flattened record larger than any ULog message is rejected. '''
        # each array fits the 16-bit array cap, together they exceed 65535
        content = self._build(
            ('F', b'big:uint64_t timestamp;uint8_t[40000] a;uint8_t[40000] b;'),
            ('A', struct.pack('<BH', 0, 1) + b'big'))
        ulog = pyulog.ULog(BytesIO(content))
        assert ulog.file_corruption
        assert not ulog.data_list

    def test_valid_wide_nested_format_parses(self):
        ''' Legal, deeply/wide nested formats still parse, field for field. '''
        content = self._build(
            ('F', b'inner:uint8_t[4] v;'),
            ('F', b'outer:uint64_t timestamp;inner[3] x;'),
            ('A', struct.pack('<BH', 0, 1) + b'outer'))
        # 8 byte timestamp + 3 * 4 bytes = 20 byte record
        record = struct.pack('<Q', 42) + bytes(range(12))
        content += self._data_msg(1, 42, bytes(range(12)))
        assert len(record) == 20
        ulog = pyulog.ULog(BytesIO(content))
        assert not ulog.file_corruption
        dataset = ulog.get_dataset('outer')
        assert dataset.data['timestamp'][0] == 42
        assert dataset.data['x[2].v[3]'][0] == 11
        assert len(dataset.field_data) == 13

    def test_valid_deep_nesting_parses(self):
        ''' A legal 50-level nesting chain (below the guard) is accepted. '''
        messages = [('F', b't0:uint8_t v;')]
        for i in range(1, 50):
            messages.append(('F', ('t%d:t%d a;' % (i, i - 1)).encode()))
        messages.append(('F', b'top:uint64_t timestamp;t49 root;'))
        messages.append(('A', struct.pack('<BH', 0, 1) + b'top'))
        ulog = pyulog.ULog(BytesIO(self._build(*messages)))
        assert not ulog.file_corruption
        assert [d.name for d in ulog.data_list] == []  # no data messages yet

    def _two_topic_log(self, rows=200):
        messages = [
            ('F', b't1:uint64_t timestamp;uint8_t x;'),
            ('F', b't2:uint64_t timestamp;uint16_t y;'),
            ('A', struct.pack('<BH', 0, 1) + b't1'),
            ('A', struct.pack('<BH', 0, 2) + b't2'),
        ]
        frames = []
        for i in range(rows):
            frames.append(self._data_msg(1, 1000 + i, bytes([i & 0xFF])))
            frames.append(self._data_msg(2, 2000 + i, struct.pack('<H', i)))
        messages.extend(('D', f[3:]) for f in frames)
        content = self._build(*messages)
        return content, frames

    def test_corrupt_message_resynchronizes(self):
        ''' After a destroyed frame, data before it and data from the next
        valid frame onward are all retained, and the log is flagged. '''
        content, frames = self._two_topic_log()
        victim = frames[60]
        # locate the victim frame inside the serialized file
        offset = content.find(victim)
        assert offset >= 0
        bad = bytearray(content)
        bad[offset] = 0
        bad[offset + 1] = 0  # zero msg_size: framing is destroyed

        handle = _CountingBytesIO(bytes(bad))
        ulog = pyulog.ULog(handle)
        assert ulog.file_corruption

        topic1 = set(ulog.get_dataset('t1').data['timestamp'].tolist())
        topic2 = set(ulog.get_dataset('t2').data['timestamp'].tolist())
        # frames[60] is t1's 30th record (timestamp 1030): only that single
        # record is lost; the very next frame resynchronizes the stream
        assert topic1 == {1000 + i for i in range(200)} - {1030}
        assert topic2 == {2000 + i for i in range(200)}

        # duplicated reads stay below 5% of the file size
        assert handle.bytes_read - len(bad) <= len(bad) * 0.05

    def test_resync_via_sync_marker(self):
        ''' A SYNC sequence is used as the explicit resynchronization point. '''
        content, frames = self._two_topic_log()
        victim = frames[80]
        offset = content.find(victim)
        victim_size = struct.unpack('<H', victim[:2])[0]
        bad = bytearray(content)
        # zero length: framing is lost immediately, without swallowing more
        # frames, so the resync window starts exactly at the corrupt frame
        bad[offset] = 0
        bad[offset + 1] = 0
        # a full SYNC message (header + 8 sync bytes) right after the victim
        sync_message = self._message('S', pyulog.ULog.SYNC_BYTES)
        insert_at = offset + 3 + victim_size
        bad[insert_at:insert_at] = sync_message

        ulog = pyulog.ULog(BytesIO(bytes(bad)))
        assert ulog.file_corruption
        assert ulog._sync_seq_cnt == 1  # pylint: disable=protected-access
        topic1 = set(ulog.get_dataset('t1').data['timestamp'].tolist())
        # only the victim row (ts 1040) is lost; everything else is retained
        assert topic1 == {1000 + i for i in range(200)} - {1040}
        assert set(ulog.get_dataset('t2').data['timestamp'].tolist()) == \
            {2000 + i for i in range(200)}

    def test_trailing_garbage_is_recovered_from(self):
        ''' Garbage appended after valid data does not lose the valid data. '''
        content, _ = self._two_topic_log(rows=50)
        bad = content + bytes((i * 37) & 0xFF for i in range(300))
        ulog = pyulog.ULog(BytesIO(bad))
        assert ulog.file_corruption
        assert len(ulog.get_dataset('t1').data['timestamp']) == 50
        assert len(ulog.get_dataset('t2').data['timestamp']) == 50

    def test_truncated_message_is_flagged(self):
        ''' A file cut in the middle of a message keeps all earlier rows. '''
        content, frames = self._two_topic_log()
        cut = content.find(frames[120]) + 5
        ulog = pyulog.ULog(BytesIO(content[:cut]))
        assert ulog.file_corruption
        topic1 = set(ulog.get_dataset('t1').data['timestamp'].tolist())
        assert {1000 + i for i in range(60)} <= topic1

    def test_malformed_logs_never_raise(self):
        ''' A battery of malformed definitions returns normally or raises
        ULogException, never RecursionError or other exceptions. '''
        variants = [
            self._build(('F', b'loop:loop x;'),
                        ('A', struct.pack('<BH', 0, 1) + b'loop')),
            self._build(('F', b'a:b[2] x;'), ('F', b'b:a[2] y;'),
                        ('A', struct.pack('<BH', 0, 1) + b'a')),
            self._build(('F', b'big:uint8_t[40000] a;uint8_t[40000] b;'),
                        ('A', struct.pack('<BH', 0, 1) + b'big')),
        ]
        for blob in variants:
            try:
                ulog = pyulog.ULog(BytesIO(blob))
            except pyulog.ULogException:
                continue
            assert ulog.file_corruption


class TestDataStringFields(unittest.TestCase):
    '''
    Tests the ULog.Data helpers that combine char array fields into strings.
    '''

    def _make_data(self, field_data, data_dict):
        ''' Build a ULog.Data object without going through a log file. '''
        data_obj = object.__new__(pyulog.ULog.Data)
        data_obj.name = 'test_topic'
        data_obj.field_data = [pyulog.ULog._FieldData(name, type_str)  # pylint: disable=protected-access
                               for name, type_str in field_data]
        data_obj.data = data_dict
        return data_obj

    def test_string_field_from_log_file(self):
        '''
        The transponder_report topic of the px4 events sample log has a
        char[9] 'callsign' field, stored as 9 individual columns.
        '''
        ulog_file_name = os.path.join(TEST_PATH, 'sample_px4_events.ulg')
        ulog = pyulog.ULog(ulog_file_name)
        topic = ulog.get_dataset('transponder_report')
        assert topic.list_string_fields() == ['callsign']
        strings = topic.get_string_field('callsign')
        assert len(strings) == len(topic.data['timestamp'])
        # compare against a manual combination of the char columns
        columns = [topic.data['callsign[{}]'.format(i)] for i in range(9)]
        for sample, string in enumerate(strings):
            raw = bytes(int(column[sample]) & 0xff for column in columns)
            assert string == raw.split(b'\x00', 1)[0].decode('utf-8', 'replace')

    def test_string_field_conversion(self):
        ''' Char columns are joined per sample and cut at the first NUL. '''
        # 2 samples of a char[5] field: 'ab' (NUL-padded), then a sample
        # with an invalid utf-8 byte: 'c\xffd'
        sample_bytes = [b'ab\x00zz', bytes([0x63, 0xff, 0x64, 0x00, 0x00])]
        columns = {}
        for i in range(5):
            column = np.array([sample[i] for sample in sample_bytes],
                              dtype=np.uint8)
            columns['text[{}]'.format(i)] = column.view(np.int8)
        field_data = [('text[{}]'.format(i), 'char') for i in range(5)]
        data_obj = self._make_data(field_data, columns)
        assert data_obj.list_string_fields() == ['text']
        strings = data_obj.get_string_field('text')
        assert list(strings) == ['ab', 'c\ufffdd']

    def test_plain_char_and_non_char_fields(self):
        ''' A plain char field is a 1-char string field; other types are not
        string fields and requesting them raises a KeyError. '''
        field_data = [('timestamp', 'uint64_t'), ('flag', 'char')]
        data_dict = {'timestamp': np.array([1, 2], dtype=np.uint64),
                     'flag': np.array([ord('y'), ord('n')], dtype=np.int8)}
        data_obj = self._make_data(field_data, data_dict)
        assert data_obj.list_string_fields() == ['flag']
        assert list(data_obj.get_string_field('flag')) == ['y', 'n']
        with self.assertRaises(KeyError):
            data_obj.get_string_field('timestamp')
        with self.assertRaises(KeyError):
            data_obj.get_string_field('does_not_exist')


# vim: set et fenc=utf-8 ft=python ff=unix sts=4 sw=4 ts=4
