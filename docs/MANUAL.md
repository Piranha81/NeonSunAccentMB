# Accent User Manual

Multi-band transient shaper

---

## 1. What Accent does

Transient shaping adjusts how strongly a sound starts (its initial hit) and how
long its body lasts after that hit. Accent does this with two direct controls —
Attack and Sustain — and can additionally split the signal into up to four
frequency bands so each band gets its own amount of transient shaping.

Typical uses:

- Drums and percussion: punchier kicks, tighter snares, drier toms.
- Guitars and bass: more pick definition, tamer fret noise, fatter decay.
- Synths and loops: sharper plucks, softer note starts.

Accent can be inserted on individual tracks, group buses, or the master bus.
On buses and the master bus, keep your gain staging close to unity and compare
processed versus unprocessed levels by ear before committing to deeper settings.

<!-- SCREENSHOT: plugin-interface.png — Insert a full-width screenshot of the Accent plugin interface -->

## 2. Interface at a glance

| Area | Contained controls |
|---|---|
| Header (top-left) | Plugin identity: NEON SUN / Accent, "multi-band transient shaper" |
| Central canvas | Input spectrum display, band strip cards, crossover node markers, circled + insert marker |
| Band strip cards | Attack and Sustain boxes with GR readout, per-band Bypass, Solo/Mute, Aggressive |
| Footer | Mix knob, Output knob, global Bypass (power), Settings (gear) |

<!-- SCREENSHOT: transient-section.png — Insert a screenshot highlighting the Attack and Sustain section -->

### Main controls

| Control | Function | Practical use |
|---|---|---|
| Attack box | Shapes the initial transient portion of the signal | Drag up for more punch, down for softer starts |
| Sustain box | Shapes the body and decay portion after the initial transient | Drag up to lengthen ring and body, down to tighten and dry |
| GR readout | Shows the measured processing amount in dB inside each box | Monitor it while processing; disappears at very small values |
| Mix | Blends the processed signal with the original signal (0 % to 100 %) | Use below 100 % to keep natural character |
| Output | Adjusts the final output level (-24 dB to +12 dB) | Compensate for level changes caused by processing |
| Bypass (power, per band) | Switches processing for that band on and off | A/B one band without touching its values |
| Bypass (power, footer) | Switches the whole plugin in and out | Quick global A/B comparison |
| Solo/Mute (per band) | Listens to one band alone or removes it from the output | Fine-tune a single band in isolation |
| Aggressive (per band) | Switches that band between standard and punchier processing character | Enable on bands that need more bite |
| Circled + (canvas) | Inserts a crossover node and creates a new band | Split the signal for per-band shaping |
| Settings (gear) | Opens the spectrum display settings panel | Tailor the analyzer to your screen and material |

<!-- SCREENSHOT: attack-knob.png — Insert a close-up screenshot of the Attack knob -->
<!-- SCREENSHOT: sustain-knob.png — Insert a close-up screenshot of the Sustain knob -->
<!-- SCREENSHOT: gain-reduction-meter.png — Insert a screenshot of the GR readout while processing an audio signal -->

## 3. Attack and Sustain

- **Attack** shapes the *start* of a sound: the pick, the stick, the pluck, the
  initial slam.
- **Sustain** shapes everything shortly *after* that start: body, decay, ring,
  and the tail that defines how long a note feels.

### Percentage display and normalization

Attack and Sustain are shown as percentages. The percentage scale is
normalized so that the end of each control's travel is +100 % (or -100 %).
Because the two controls cover different gain ranges, the same number means a
different amount on each:

| Control | Display | Underlying amount |
|---|---|---|
| Attack | +50 % | +7.5 dB |
| Attack | +100 % | +15 dB |
| Sustain | +50 % | +12 dB |
| Sustain | +100 % | +24 dB |

- +50 % on Attack and +50 % on Sustain therefore do **not** represent the same
  underlying dB amount.
- 0 % means no boost and no reduction for that control.
- Good starting habit: work between 0 % and +50 %, then fine-tune.
- One percentage step is smaller on Attack (0.15 dB per percentage) than on
  Sustain (0.24 dB per percentage), which is why Sustain can feel snappier to
  adjust.

### On-screen formats

| Situation | Display |
|---|---|
| Full positive travel | +100 % |
| Mid positive travel | +50 % |
| Neutral | 0 % |
| Negative travel | -37 % |
| Full negative travel | -100 % |

Positive values show an optional plus sign; negative values always show the
minus sign.

### How to set values

- **Drag**: click and drag vertically inside the box. Dragging up increases the
  value, dragging down decreases it. A 250-pixel drag covers the full range.
- **Mouse wheel**: rolling the wheel over a box steps the value in small
  increments. Hold Shift for extra fine steps.
- **Double-click**: resets that one control to 0 %. This does not bypass or
  disable anything else — the other control and all bands stay exactly as they
  are.

## 4. Typing a value

Hovering an Attack or Sustain box shows its current value. Click the numerical
value to type a new one.

Accepted typed formats (sign and spacing are both optional):

| Typed text | Result on Attack |
|---|---|
| 50 % | +50 % |
| +50 % | +50 % |
| -37 % | -37 % |
| 50% | +50 % |
| -37% | -37 % |

- A typed value outside the control's range is clamped to the largest value the
  control accepts (for example, "300 %" becomes +100 % on Attack).
- Bare dB values are not accepted in the percentage fields. Type percentages
  only.

<!-- SCREENSHOT: typed-percentage-value.png — Insert a screenshot showing a typed percentage value such as +50 % in the Attack or Sustain field -->

## 5. GR readout

Each Attack and Sustain box contains a numeric GR readout between the two
shape curves.

- In single-band mode, the readout shows the measured processing amount of that
  box, with the correct sign: gain increases read "+6.0 dB", reductions read
  "-6.0 dB".
- Values at or very near zero are not displayed, so a neutral box stays visually
  quiet.
- The readout picks a stable peak value, holds it for about a second, and then
  fades out rather than flickering — treat it as an indicator, not an
  oscilloscope.
- In multiband mode, the GR display currently shows the processing magnitude
  without a meaningful per-band sign, so values are displayed as positive dB.
  It does not yet represent signed gain reduction per band.

<!-- SCREENSHOT: gr-readout-signed.png — Insert a screenshot showing the GR readout with a signed dB value during single-band processing -->

## 6. Mix and Output

- **Mix** blends the processed signal with the original signal, from 0 %
  (original only) to 100 % (fully processed). It defaults to 100 %.
- **Output** adjusts the final output level from -24 dB to +12 dB. It defaults
  to 0.0.

Practical advice:

- If full-amount shaping sounds too aggressive, pull Mix back to 60–80 %. This
  preserves the natural transient character of the source while keeping the
  added control. Parallel transient shaping usually sounds more believable than
  pushing one knob to its limit.
- Boosting Attack or reducing Sustain can change the perceived level of your
  source. Use Output to re-match levels while comparing: alternately bypass the
  plugin and adjust Output by ear until the loudness difference disappears.

<!-- SCREENSHOT: mix-output-controls.png — Insert a screenshot highlighting the Mix and Output controls -->

## 7. Multiband processing

Multiband mode lets you apply different transient shaping amounts to different
frequency regions.

### When multiband helps

- Kick wants punch while the low bass below it must stay untouched.
- Snare body should grow without adding bite to the cymbals.
- Bass stays tight in the lows while its growl gets presence in the mids.
- A full mix needs coordinated shaping per frequency region instead of one
  amount for everything.

Single-band mode is the right choice when one global amount is enough: it is
simpler, and the GR readout shows signed values. Switch to multiband once you
notice that one region needs something the rest does not.

### Band controls

Crossover nodes appear on the spectrum display as colored markers. Each
frequency region gets its own band strip card directly below it, containing:

- **Attack and Sustain boxes** — same behavior as described in Section 3,
  fully independent per band.
- **Bypass** — switches processing for that band only.
- **Solo/Mute** — isolates or silences that band for focused tuning.
- **Aggressive** — switches that band to the punchier processing character.

### Adjusting crossbands and frequencies

- Hover the spectrum canvas in an empty area and click the circled + marker to
  insert a crossover and add a band.
- Drag any node marker horizontally to move its crossover frequency. Nodes are
  clamped so bands keep a usable width and never cross each other.
- Double-click a node marker to remove it. Its two neighboring regions merge
  back into one band.
- Up to four bands process audio at once. Further insertions are ignored until
  you remove a node.

### GR display in multiband mode

As noted in Section 5: multiband GR readouts show the processing magnitude as
positive dB and do not yet distinguish increase from reduction per band.

<!-- SCREENSHOT: multiband-view.png — Insert a screenshot of the multiband controls or multiband view -->

## 8. Spectrum display and settings

The central canvas is an input-only spectrum display: it shows the incoming
signal so you can place crossovers against real content, not the processed
result.

Click the gear icon in the footer to open the spectrum settings panel:

| Setting | What it does |
|---|---|
| FFT Size | Frequency resolution of the display (larger = finer, slower) |
| Average Time | How quickly the display settles and follows |
| Smoothing | Averages neighbouring frequency points for a calmer trace |
| Tilt | Applies a gentle frequency tilt to the trace |
| Range (Top / Bottom) | Sets the vertical dB range of the display |
| Overlap | Analysis window overlap; smoothness of the trace in time |
| Window | Analysis window shape |
| Lookahead | Enables the 2 ms detector lookahead |

- **Lookahead** improves onset detection accuracy at the cost of plugin
  latency. When you change it, hosts apply the new latency when playback
  restarts. Toggle it click-free while the session plays.
- **Reset** restores the spectrum *display* settings to their defaults. It does
  not touch your audio processing values.

## 9. Bypass, Solo/Mute, and Aggressive

- **Global Bypass (footer power button)**: compares full plugin-out versus
  full plugin-in. All values are retained.
- **Per-band Bypass (power icon on a band card)**: takes that band out of
  processing, A/B one region at a time.
- **Solo on a band card**: hear that band's processing in isolation, useful
  for finding exactly where a crossover should sit.
- **Mute on a band card**: removes that band from the output, handy for hearing
  what the surrounding bands contribute.
- **Aggressive (bolt icon)**: switches that band between the standard and the
  punchier processing character. Turn it on where you want more evident shaping
  from the same percentage.

## 10. Practical workflows

### Punchy drums

1. Insert Accent on the drum bus or individual drum track.
2. Start with Mix near 100 %.
3. Increase Attack slightly to emphasize the initial hit.
4. Adjust Sustain to control ring or body.
5. Use Output to restore a comparable perceived level.

### Tighter bass

1. Insert Accent on the bass track.
2. Reduce Sustain to tighten low-end decay.
3. Use Mix if the result becomes too artificial.
4. Adjust Output for level matching.

### More presence on guitars or synths

1. Insert Accent on the track.
2. Increase Attack for pick, pluck, or transient emphasis.
3. Increase Sustain if the part needs more body.
4. Use Mix to blend the shaped signal with the dry signal.

## 11. Quick reference

| Goal | Suggested starting point |
|---|---|
| More drum attack | Increase Attack |
| Softer drum attack | Reduce Attack |
| More snare body | Increase Sustain |
| Tighter snare | Reduce Sustain |
| Tighter bass | Reduce Sustain |
| More guitar pick | Increase Attack |
| More synth pluck definition | Increase Attack |
| Preserve natural character | Use Mix below 100 % |

## 12. Practical examples

- More drum attack: increase Attack.
- Tighter or softer drum attack: reduce Attack.
- More body or ring on a snare: increase Sustain.
- Tighter, drier snare: reduce Sustain.
- More pick attack on guitar: increase Attack.
- More sustain on a guitar part: increase Sustain.
- Tighter bass: reduce Sustain.
- More presence on a synth pluck: increase Attack.
