# Beat Lens — OBS focus-pull-to-the-beat filter

A native OBS video filter (Windows x64, OBS 32). It defocuses the picture like a fast photo lens, with real bokeh. **Up to 4 lenses** keep areas in focus, and they **pull focus in and out with the music** from any OBS audio.

![preview](docs/preview.jpg)

1: one focus circle · 2: four different lenses with setup outlines (loupe, fisheye, small circle, tilt-shift band) · 3: swirly vintage bokeh · 4: tilted tilt-shift band with 6-blade bokeh

## What it does

- **Defocus / bokeh**: a variable-radius gather blur in linear light, with highlight boosting so lights bloom into bokeh balls. The shapes are *Round*, *Aperture blades* (3–12, rotatable), *Anamorphic oval*, *Swirly vintage* (cat-eye, Helios-like), *Mirror lens* (donut) and *Soft*.
- **Lenses 1–4**, each with its own settings:
  - shape: **circle**, **ellipse** (width/height, angle) or **band** (tilt-shift, angle), plus position, radius and edge softness
  - type: *Focus spot* (sharp inside a defocused frame) or *Blur spot* (a defocused area in a sharp frame)
  - optics: **magnification** (loupe), **fisheye / pincushion**, **chromatic aberration** towards the edge, **glass rim** (edge light + vignette)
  - beat behaviour:
    - *Pulse*: rest → beat focus → rest, shaped by focus-in, hold and fade-out times
    - *Toggle*: focus / unfocus on alternate beats
    - *Follow loudness*: focus follows the band's level
    - *None*: stays at the rest focus
  - **Listen to**: full range, bass/kick, mids/snare or highs/hats
  - **React on every Nth beat** plus a **beat offset**, so several lenses can *take turns* (lens 2 on beats 1, 3, 5…, lens 3 on 2, 4, 6…)
  - **Radius pulse** and **Jump to new spot on beat** (golden-angle orbit around the base position)
- **Beat source**:
  - **All playing audio**: the final mix of an output track (1–6). Everything audible on that track is summed.
  - **One audio source**: any source with audio (media source, desktop audio, mic…)
  - **Fixed BPM**: no audio needed
- **Show lens outlines + beat lights**: a setup overlay that draws each lens's outline (brightness = current focus) and 4 lights at the top-left that flash on full / bass / mid / high beats

## Beat detection

The audio is mono-mixed, then split into 4 bands with biquads: full, bass < 140 Hz, mids 300 Hz – 2.5 kHz, highs > 5 kHz. Band energy is measured every ~10.7 ms. An onset fires when the energy is above *ratio × its ~1 s running average* and rising. The ratio comes from *Sensitivity*. *Min. time between beats* and a *Silence gate* stop double triggers and triggers on noise. Each band also has an auto-gained loudness envelope, used by *Follow loudness*. The OBS log prints beat counts and a rough bass tempo every 10 s.

On a synthetic 128 BPM track (`build\beat-test.exe`), it detects every kick 469 ms apart with ~20 ms latency, and the tempo estimate is 128.3 BPM.

## Build / install

```
build.cmd      # MSVC Build Tools + Ninja -> build\beat-lens.dll
install.cmd    # copies to %ProgramData%\obs-studio\plugins\beat-lens  (restart OBS)
```

Then add the filter in OBS: right-click a source or scene → *Filters* → *Effect Filters* → **+** → *Beat Lens*.

Dependencies go in `deps/`, either next to this file or in the parent folder:
- `deps/obs-studio/`: `git clone --depth 1 --branch 32.1.2 https://github.com/obsproject/obs-studio deps/obs-studio` (only the `libobs` headers are used)
- `deps/obslib/obs.lib`: an import library made from the installed `obs.dll`. See `mklib.cmd` in [obsFxMediaPipe](https://github.com/mrarm84/obsFxMediaPipe).
- `deps/opencv/` (OpenCV 5.1 prebuilt): only needed for the test tools, not for the plugin

## Tests without the OBS UI

- `build\beat-test.exe [out.wav]`: offline detector test on a synthetic kick/hat track (optionally writes it as a WAV)
- `tests\batch.cmd`: renders presets with headless libobs (D3D11) into `tests\out\` (Fixed BPM mode)
- `set BL_AUDIO=<file>` before `tests\run.cmd ...`: plays that file through an OBS media source into the track-1 mix, which tests the real audio path

## Files

- `src/beat-lens.cpp`: the filter (settings, audio hookup, beat → lens envelopes, render passes)
- `src/beat-detector.cpp/.hpp`: band-split onset detector, lock-free outputs
- `data/effects/beat-lens.effect`: shaders: downsample → bokeh gather (half res) → composite (lens optics, rim, overlay)
