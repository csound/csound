"""Check the text passed from ctcsound to Csound's message buffer."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

PYTHON_DIR = os.path.join(os.path.dirname(__file__), '..', '..', 'languages', 'python')
sys.path.insert(0, PYTHON_DIR)
import ctcsound

# From msg_attr.h
TYPE_MASK = 0x7000
DEFAULT = 0x0000
ERROR = 0x1000
INFO = 0x6000
FG_ATTR_MASK = 0x0088
FG_COLOR_MASK = 0x0107

ORCHESTRA = """sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  out(oscili:a(0.1, 440))
endin
instr 2
  y:i = ftlen(99)
endin
"""

TWO_CHANNEL_ORCHESTRA = """sr = 48000
ksmps = 64
nchnls = 2
0dbfs = 2
instr 1
  a1 = oscili:a(2, 440)
  out(a1, a1 * 0)
endin
"""

CLIPPING_ORCHESTRA = """sr = 48000
ksmps = 64
nchnls = 1
0dbfs = 1
instr 1
  out(oscili:a(2, 440))
endin
"""

# Csound's own report of a run: what it says whatever the run did.
REPORT = ('--Csound version', 'ksmps = 64', 'new alloc for instr 1',
          'SECTION 2', 'overall amps', 'Elapsed time')

# A run, its messages echoed by the buffer: argv is ctcsound's directory and
# the orchestra.
ECHOED = """
import sys
sys.path.insert(0, sys.argv[1])
import ctcsound
cs = ctcsound.Csound()
cs.create_message_buffer(True)
for option in ('-n', '-d'):
    cs.set_option(option)
cs.compile_orc(sys.argv[2])
cs.event_string('i 1 0 0.01\\ns\\ni 1 0 0.01\\ne\\n')
cs.start()
while cs.perform_ksmps() == 0:
    pass
cs.reset()
"""


class TestMessages(unittest.TestCase):

    def setUp(self):
        self.cs = ctcsound.Csound()
        self.cs.create_message_buffer(False)

    def tearDown(self):
        self.cs.destroy_message_buffer()
        self.cs.destroy()

    def test_message_percent_format(self):
        self.cs.message('value %d, %s\n', 42, '50% café')
        self.assertEqual(self.cs.first_message(), 'value 42, 50% café\n')

    def test_message_brace_format(self):
        self.cs.message('{} voices, {}\n', 3, '50% café')
        self.assertEqual(self.cs.first_message(), '3 voices, 50% café\n')

    def test_message_s_percent_format(self):
        self.cs.message_S(0, 'format %d\n', 42)
        self.assertEqual(self.cs.first_message(), 'format 42\n')
        self.assertEqual(self.cs.first_message_attr(), 0)

    def test_message_s_brace_format_preserves_attributes(self):
        attributes = 0x4000  # CSOUNDMSG_WARNING from msg_attr.h
        self.cs.message_S(attributes, '{} voices, {}\n', 3, '50% café')
        self.assertEqual(self.cs.first_message(), '3 voices, 50% café\n')
        self.assertEqual(self.cs.first_message_attr(), attributes)

    def message_log(self, orchestra, score, options=()):
        """A run's buffered (attr, text) fragments, in order."""
        for option in ('-n', '-d', *options):
            self.cs.set_option(option)
        self.cs.compile_orc(orchestra)
        self.cs.event_string(score)
        self.cs.start()
        while self.cs.perform_ksmps() == 0:
            pass
        self.cs.reset()
        said = []
        while self.cs.message_cnt():
            said.append((self.cs.first_message_attr(), self.cs.first_message()))
            self.cs.pop_first_message()
        return said

    def line_fragments(self, said, marker):
        """The buffered fragments making up the line containing marker."""
        start = next(i for i, (_, text) in enumerate(said) if marker in text)
        fragments = []
        for attr, text in said[start:]:
            fragments.append((attr, text))
            if '\n' in text:
                return fragments
        self.fail('no line ending for %r' % marker)

    def report_tail(self, said, marker):
        """The buffered fragments from marker to the end of the run."""
        start = next(i for i, (_, text) in enumerate(said) if marker in text)
        return said[start:]

    def performed(self, score):
        """A run of ORCHESTRA's score to its end, and what it said, as
        (type, text): the statistics come at the reset."""
        said = self.message_log(ORCHESTRA, score)
        return [(attr & TYPE_MASK, text) for attr, text in said]

    def test_overall_amps_report_has_one_message_type(self):
        score = 'i 1 0 0.01\ns\ni 1 0 0.01\ne\n'
        fragments = self.line_fragments(
            self.message_log(TWO_CHANNEL_ORCHESTRA, score), 'overall amps:')
        self.assertTrue(fragments[0][1].endswith('overall amps:'))
        self.assertEqual(len(fragments), 4)
        self.assertTrue(fragments[-1][1].endswith('\n'))
        for attr, text in fragments:
            self.assertEqual(attr & TYPE_MASK, INFO, repr((attr, text)))

    def check_coloured_report(self, option, check_silent=False):
        score = 'i 1 0 0.01\ns\ni 1 0 0.01\ne\n'
        fragments = self.line_fragments(
            self.message_log(TWO_CHANNEL_ORCHESTRA, score, (option,)),
            'overall amps:')
        self.assertEqual(len(fragments), 4)
        for attr, text in fragments:
            self.assertEqual(attr & TYPE_MASK, INFO, repr((attr, text)))
        value_attr, value_text = fragments[1]
        self.assertNotEqual(value_attr & (FG_ATTR_MASK | FG_COLOR_MASK), 0,
                            repr((value_attr, value_text)))
        if check_silent:
            self.assertIn('      0  ', fragments[2][1])

    def test_overall_amps_report_keeps_type_in_db_mode(self):
        self.check_coloured_report('-m 96', check_silent=True)

    def test_overall_amps_report_keeps_type_with_colours(self):
        self.check_coloured_report('-m 768')

    def test_other_amplitude_reports_keep_default_type(self):
        score = 'i 1 0 0.01\ns\ni 1 0 0.01\ne\n'
        said = self.message_log(ORCHESTRA, score, ('-m 1',))
        for marker in ('sect peak amps:', 'M:'):
            with self.subTest(marker=marker):
                fragments = self.line_fragments(said, marker)
                self.assertGreater(len(fragments), 2)
                self.assertTrue(fragments[-1][1].endswith('\n'))
                for attr, text in fragments:
                    self.assertEqual(attr & TYPE_MASK, DEFAULT, repr((attr, text)))

    def test_overall_amps_line_has_info_newline_with_performance_error(self):
        said = self.message_log(ORCHESTRA, 'i 1 0 0.01\ni 2 0 0.01\ne\n')
        fragments = self.line_fragments(said, 'overall amps:')
        self.assertTrue(fragments[-1][1].endswith('\n'))
        for attr, text in fragments:
            self.assertEqual(attr & TYPE_MASK, INFO, repr((attr, text)))
        errors = self.line_fragments(said, 'errors in performance')
        self.assertEqual(len(errors), 1)
        self.assertEqual(errors[0][0] & TYPE_MASK, ERROR)
        self.assertFalse(errors[0][1].startswith('\n'))
        self.assertTrue(errors[0][1].endswith('\n'))
        info_only = ''.join(text for attr, text in said
                            if (attr & TYPE_MASK) == INFO)
        self.assertRegex(
            info_only,
            r'overall amps:[^\n]*\nElapsed time at end of performance:')
        console = ''.join(text for _, text in self.report_tail(said, 'overall amps:'))
        self.assertRegex(
            console,
            r'overall amps:[^\n]*\n\d+ errors in performance\n'
            r'Elapsed time at end of performance:')

    def test_overall_amps_line_has_info_newline_with_clipping(self):
        said = self.message_log(CLIPPING_ORCHESTRA, 'i 1 0 0.01\ne\n')
        fragments = self.line_fragments(said, 'overall amps:')
        self.assertTrue(fragments[-1][1].endswith('\n'))
        for attr, text in fragments:
            self.assertEqual(attr & TYPE_MASK, INFO, repr((attr, text)))
        out_of_range = self.line_fragments(said, 'overall samples out of range:')
        self.assertFalse(out_of_range[0][1].startswith('\n'))
        self.assertTrue(out_of_range[-1][1].endswith('\n'))
        for attr, text in out_of_range:
            self.assertEqual(attr & TYPE_MASK, ERROR, repr((attr, text)))
        info_only = ''.join(text for attr, text in said
                            if (attr & TYPE_MASK) == INFO)
        self.assertRegex(
            info_only,
            r'overall amps:[^\n]*\nElapsed time at end of performance:')
        console = ''.join(text for _, text in self.report_tail(said, 'overall amps:'))
        self.assertRegex(
            console,
            r'overall amps:[^\n]*\n\t   overall samples out of range:'
            r'.*\nElapsed time at end of performance:')

    def test_a_run_reports_itself_as_information(self):
        said = self.performed('i 1 0 0.01\ns\ni 1 0 0.01\ne\n')
        errors = ''.join(text for kind, text in said if kind == ERROR)
        information = ''.join(text for kind, text in said if kind == ctcsound.CSOUNDMSG_INFO)
        for line in REPORT:
            self.assertNotIn(line, errors)
            self.assertIn(line, information)

    def test_an_init_error_is_still_an_error(self):
        said = self.performed('i 2 0 0.01\ne\n')
        errors = ''.join(text for kind, text in said if kind == ERROR)
        self.assertIn('INIT ERROR in instr 2', errors)

    def test_echoed_information_goes_where_errors_go(self):
        """The buffer's echo sends errors to stderr and the rest to stdout,
        on every platform: information goes with the errors it was sent as,
        not into a host's stdout."""
        result = subprocess.run([sys.executable, '-c', ECHOED, PYTHON_DIR, ORCHESTRA],
                                capture_output=True, text=True, timeout=60)
        self.assertEqual(result.returncode, 0, result.stderr)
        for line in REPORT:
            self.assertIn(line, result.stderr)
            self.assertNotIn(line, result.stdout)

    def test_the_command_keeps_information_off_stdout(self):
        """The default callback, the csound command's: on Windows it sends the
        default type to stdout, where `-o stdout` writes the audio."""
        default = Path(__file__).resolve().parents[2] / 'build' / 'csound'
        executable = Path(os.environ.get('CSOUND_TEST_EXECUTABLE', default)).resolve()
        if not executable.is_file():
            self.skipTest('Set CSOUND_TEST_EXECUTABLE to the built csound command')
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / 'clean.csd'
            source.write_text('<CsoundSynthesizer>\n<CsInstruments>\n' + ORCHESTRA
                              + '</CsInstruments>\n<CsScore>\ni 1 0 0.01\ns\ni 1 0 0.01\n'
                              'e\n</CsScore>\n</CsoundSynthesizer>\n')
            result = subprocess.run([str(executable), '-n', '-d', str(source)],
                                    cwd=directory, capture_output=True, text=True,
                                    timeout=30)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        for line in REPORT:
            self.assertIn(line, result.stderr)
            self.assertNotIn(line, result.stdout)


if __name__ == '__main__':
    unittest.main()
