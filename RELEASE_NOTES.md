# bread-mp3 0.0.2-1

- Detect hardware audio clock drift at runtime from /proc/asound/card0/pcm0p/sub0/hw_params (compensates for the Atmel SAMA5/DA7213 44100 Hz clock running at 1031250/23, about 1.67% fast).
- Add a 4-point cubic (Hermite) PCM resampler that toggles live without restarting playback, tracks sample-rate changes without resetting on ratio updates, and keeps timing tied to decoded input samples.
- Add a single-line cyclic prompt shown once until answered (persisted in bread-mp3.state across launches and sample-rate switches) plus a Clock workaround On/Off toggle in the Menu.
- Auto-disable resampling if firmware reports an accurate hardware clock.
- Expand PulseAudio client buffer (tlength ~400 ms), ALSA fallback latency (400000 us), and MP3 decode batching (2 frames).
- Docs: correct NLS eReader audio note to state that playback requires headphones to be plugged in.
- Known limitation: only bread-mp3 is compensated; bread-music and system speech still share the underlying OS clock offset.

# bread-mp3 0.0.1-1

Pre-release (`0.0.x` only; will not advance past `0.x`).

- Written with AI (**Gemini Helium High**) and has not been independently audited or fact-checked.
- Local, unencrypted `.mp3` playback only (no M4A/AAC).
- Installed at `/opt/lib/bread-mp3/bread-mp3` to match `bread-music` layout.
- Menu opens via `Dots 1-2-3-4-5-6` or `Tab` (`m` in playback views); Help is inside the Menu. Custom-surface `Space+Dots 1-2-5` / `Space+Dots 1-3-4` / Mantis Q40 `Ctrl+M` shortcuts are documented as pending rather than faked.
- Tested on a 20-cell NLS eReader (glibc 2.26); audio playback requires headphones to be plugged in.
