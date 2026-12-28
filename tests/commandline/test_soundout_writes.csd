<CsTest>
description = "soundout and soundouts open their file and write what they are given: every sample format, one channel and two, a name as a string and as a number"

[expect]
exit = 0
output = ["test_soundout_0.raw: 4000 frames read back as written",
          "test_soundout_1.raw: 4000 frames read back as written",
          "test_soundout_4.raw: 4000 frames read back as written",
          "test_soundout_5.raw: 4000 frames read back as written",
          "test_soundout_6.raw: 4000 frames read back as written",
          "test_soundouts_4.raw: 4000 frames read back as written",
          "test_soundouts_6.raw: 4000 frames read back as written",
          "soundout.3676: 4000 frames read back as written",
          "soundout.3677: 4000 frames read back as written"]
</CsTest>
<CsoundSynthesizer>
<CsOptions>
-n -d
</CsOptions>
<CsInstruments>
sr = 8000
ksmps = 100
nchnls = 1
0dbfs = 32768

; soundout and soundouts had lost the call that opens their file: every note
; stopped at "soundout cannot open". Instrument 1 writes half a second, 4000
; frames, in each sample format, and 2 and 3 read each file back beside the
; same signals. The files are raw and hold the signal as it is, unscaled, so
; the signals are whole numbers, small enough for 8 bits where 8 bits hold
; them. ksmps does not divide the opcodes' buffer of 1024 samples, so a block
; is split across two writes, and the last write is the one made when the
; note ends. A name given as a number takes the opcodes' other entries, and
; soundouts' closed its file through soundout's structure, which crashed.

opcode Signals, aa, i
  iPeak xin
  aLeft = floor(phasor:a(50) * 2 * iPeak) - iPeak
  aRight = iPeak - floor(phasor:a(70) * 2 * iPeak)
  xout aLeft, aRight
endop

instr 1
  aLeft, aRight Signals 10000
  aSmall, aUnused Signals 100
  soundout aLeft, "test_soundout_0.raw"
  soundout aSmall, "test_soundout_1.raw", 1
  soundout aLeft, "test_soundout_4.raw", 4
  soundout aLeft, "test_soundout_5.raw", 5
  soundout aLeft, "test_soundout_6.raw", 6
  soundouts aLeft, aRight, "test_soundouts_4.raw", 4
  soundouts aLeft, aRight, "test_soundouts_6.raw", 6
  soundout aLeft, 3676, 4
  soundouts aLeft, aRight, 3677, 4
endin

; Says how many frames of the file were as written. The frames after the
; written ones count against it if anything is in them.
opcode Report, 0, Saaaak
  SName, aRead1, aWant1, aRead2, aWant2, kWritten xin
  kSame init 0
  kIndex = 0
  while kIndex < ksmps do
    if kWritten == 1 then
      kSame += (aRead1[kIndex] == aWant1[kIndex] && aRead2[kIndex] == aWant2[kIndex] ? 1 : 0)
    else
      kSame -= (aRead1[kIndex] == 0 && aRead2[kIndex] == 0 ? 0 : 1)
    endif
    kIndex += 1
  od
  if lastcycle() == 1 then
    printf "%s: %d frames read back as written\n", 1, SName, kSame
  endif
endop

; p4 the file, p5 its sample format as soundin takes one for a raw file, p6
; the peak it was written at, p7 what soundin's reading multiplies a sample
; of that format by: it takes a file's full scale to 0dbfs
instr 2
  aWant, aUnused Signals p6
  SName = p4
  aRead soundin SName, 0, p5
  kWritten = (timeinsts() <= 0.5 ? 1 : 0)
  Report SName, aRead / p7, aWant, a(0), a(0), kWritten
endin

instr 3
  aWant1, aWant2 Signals p6
  SName = p4
  aRead1, aRead2 soundin SName, 0, p5
  kWritten = (timeinsts() <= 0.5 ? 1 : 0)
  Report SName, aRead1 / p7, aWant1, aRead2 / p7, aWant2, kWritten
endin
</CsInstruments>
<CsScore>
i 1 0 0.5
i 2 1 0.6 "test_soundout_0.raw" -5 10000 1
i 2 1 0.6 "test_soundout_1.raw" -2 100 256
i 2 1 0.6 "test_soundout_4.raw" -5 10000 1
i 2 1 0.6 "test_soundout_5.raw" -6 10000 [1/65536]
i 2 1 0.6 "test_soundout_6.raw" -7 10000 32768
i 3 1 0.6 "test_soundouts_4.raw" -5 10000 1
i 3 1 0.6 "test_soundouts_6.raw" -7 10000 32768
i 2 1 0.6 "soundout.3676" -5 10000 1
i 3 1 0.6 "soundout.3677" -5 10000 1
e
</CsScore>
</CsoundSynthesizer>
