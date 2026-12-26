# SPDX-License-Identifier: GPL-3.0-or-later
# B-012: exercise the streaming MP3 decoder + mixer end to end.
#
# No .mp3 is committed (LEGAL §6). We synthesise a short sine-tone MP3 at test
# time with ffmpeg, decode+mix it to a WAV via `arcport --play-mp3 --audio-dump`,
# and check the reported frame count and rate. If ffmpeg is unavailable the test
# skips with a reason rather than failing (the mixer/resampler are covered by
# the ffmpeg-free unit tests audio_mix/resample).

if(NOT FFMPEG OR FFMPEG STREQUAL "FFMPEG-NOTFOUND")
  message(STATUS "SKIP mp3_decode: ffmpeg not available (unit tests cover mixer/resampler)")
  return()
endif()

set(mp3 "${WORKDIR}/arcport-test-tone.mp3")
set(wav "${WORKDIR}/arcport-test-tone.wav")
file(REMOVE "${mp3}" "${wav}")

# 1 second, 440 Hz sine, 44100 Hz stereo, CBR 128k. Synthetic, not game data.
execute_process(
  COMMAND "${FFMPEG}" -y -v error
          -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=1"
          -ac 2 -c:a libmp3lame -b:a 128k "${mp3}"
  RESULT_VARIABLE gen)
if(gen)
  message(FATAL_ERROR "ffmpeg failed to generate the test tone (${gen})")
endif()

execute_process(
  COMMAND "${ARCPORT}" --play-mp3 "${mp3}" --audio-dump "${wav}" --audio-rate 44100
  OUTPUT_VARIABLE out RESULT_VARIABLE rc)
if(rc)
  message(FATAL_ERROR "arcport --audio-dump failed (${rc}): ${out}")
endif()
message(STATUS "arcport: ${out}")

# Parse "frames=N" and "rate=N" from the summary line.
if(NOT out MATCHES "frames=([0-9]+)")
  message(FATAL_ERROR "no frame count in output: ${out}")
endif()
set(frames "${CMAKE_MATCH_1}")
if(NOT out MATCHES "[^_]rate=([0-9]+)")
  message(FATAL_ERROR "no rate in output: ${out}")
endif()
set(rate "${CMAKE_MATCH_1}")

# ~44100 frames for 1 s, plus decoder delay and up to one 1024-frame silent
# tail chunk from the offline dump loop. Wide tolerance.
if(frames LESS 40000 OR frames GREATER 50000)
  message(FATAL_ERROR "decoded frame count ${frames} outside [40000,50000] for a 1 s tone")
endif()
if(NOT rate EQUAL 44100)
  message(FATAL_ERROR "output rate ${rate} != 44100")
endif()

# The WAV must exist and carry a plausible amount of PCM (44 B header + data).
if(NOT EXISTS "${wav}")
  message(FATAL_ERROR "no WAV written")
endif()
file(SIZE "${wav}" wavsz)
if(wavsz LESS 100000)
  message(FATAL_ERROR "WAV too small (${wavsz} bytes) for a 1 s stereo S16 tone")
endif()

file(REMOVE "${mp3}" "${wav}")
message(STATUS "mp3_decode OK: frames=${frames} rate=${rate} wav=${wavsz}B")
