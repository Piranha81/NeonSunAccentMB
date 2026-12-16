# Accent DSP regression criteria

CTest runs the existing DSP and processor tests on every native platform. The historical Windows golden hashes remain mandatory. Bypass and neutral identity, latency, channel behavior, state handling, and other existing behavioral assertions retain their original bounds.

The permanent reference is [dsp-windows-reference.zip](../tests/fixtures/dsp-windows-reference.zip). It contains only the little-endian float32 test input and both Windows output channels for each historical fixture. Its 39 buffers match the strict [Windows reference from hosted run 49329020652](https://github.com/Piranha81/NeonSunAccentMB/actions/runs/49329020652) at Accent revision 4ef4057. The test checks the archive SHA-256, exact inventory, and sample counts before rendering. CI never generates or replaces the archive. A future intentional change to the reference requires separate review and explicit re-pinning.

## Mandatory checks

`accent_dsp_equivalence` renders all 13 fixtures in two fresh processes per build using the exact frozen input samples. Both runs must produce identical bytes, including both output channels. Every output must be finite and have the expected frame count. The two channels must also be exactly equal in these dual-mono fixtures. Cross-platform comparison uses zero sample offset and performs no resampling, alignment correction, or gain adjustment.

| Family | Rates | Max absolute sample error | Min signal-to-error ratio |
| --- | --- | --- | --- |
| 4C full-band, four fixtures | 48 kHz | 1 × 10⁻⁶ | 140 dB |
| 4E multiband, three fixtures | 48 kHz | 1.3 × 10⁻⁴ | 84 dB |
| 4M1 standard and aggressive, six fixtures | 44.1, 48, 96 kHz | 6 × 10⁻⁴ | 72 dB |

- Signal-to-error ratio is 20 log10 of reference RMS divided by the RMS of the sample-by-sample error. The minimum applies independently to the whole render and the first 100 ms. Peak error is the largest absolute sample difference over the whole render.
- Integrated RMS gain is the absolute change in whole-render RMS in dB. The limit is 0.003 dB. The max absolute RMS envelope delta is 0.008 dB across complete 1 ms bins whose reference envelope is within 45 dB of its peak. Frame counts use nearest-sample rounding.
- Spectral magnitude and wrapped phase deltas compare output spectra on identical input. The limits are 0.09 dB and 0.18 degrees, applied to the full rectangular-window spectrum and 40 ms Hann windows with half-window hops. For each fixture and transform length, include non-DC bins whose reference magnitude is within 45 dB of the maximum across that transform's frames and bins. Time-domain error checks also cover samples whose spectral or envelope bins fall below the relative floor.
- Integer-sample lag must be zero over the full render and first 100 ms. Lag uses the maximizing cross-correlation over offsets from −4 through +4 samples on a fixed overlapping interior. The phase check also detects sub-sample shifts.
- For fixtures with more than 200 ms of trailing input silence, peak absolute output in the last 50 ms must be at most 1 × 10⁻⁸. This catches late ringing in the sampled fixtures.

`accent_dsp_negative_controls` applies nine deterministic perturbations to both reference channels of all 13 fixtures using the same evaluator. It requires rejection of all 234 traces. The controls are an additive 0.003 single-sample spike, 0.1% global gain increase, one-sample delay, 0.1-sample interpolated delay, 1% gain increase during the first 25 ms of the transient, a three-bin 0.1 dB notch, late injected ringing, NaN, and incorrect length.

The spectral metrics describe fixed-fixture output differences for a nonlinear, time-varying processor. They do not measure an LTI transfer function or establish audibility. The corpus uses duplicate stereo inputs and cannot cover arbitrary inputs or establish long-run stability. The existing stereo, routing, and other behavioral checks remain necessary. The macOS CI reference comparison runs on Apple Silicon. Both Universal slices are verified structurally during distribution validation.

The approved bounds follow the measured production results on repeated hosted captures. The worst macOS residual was in the 96 kHz attack, with a 4.69 × 10⁻⁴ peak error and 74.82 dB first-100-ms signal-to-error ratio. The offline DF2T probe isolated contraction in the crossover as the earliest divergence, while the integrated detector reference and held gain still differed after the crossover was made exact. The experiment was removed. Production uses its original arithmetic.
