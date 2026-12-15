"""Verify Accent DSP reference renders or exercise the same metric limits with faults."""

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path
import zipfile
import numpy as np

REFERENCE_SHA256 = "a45edcdb5d176e7c9d1a9baf6c0120a431bfa37f2fd66bea08cc560918d2d4f8"
CASES = {**{f'4c-{i}': 48000 for i in range(4)}, **{f'4e-{i}': 48000 for i in range(3)}}
CASES.update({f'4m1-{rate}-{mode}': rate for rate in (44100,48000,96000)
              for mode in ('standard','aggressive')})
TINY = 1e-300

def rms(signal):
    return float(np.sqrt(np.mean(signal * signal)))

def db(ratio):
    return 20 * np.log10(np.maximum(ratio, TINY))

def spectral(ref, out, rate):
    # Output-to-output spectral ratios on identical input. The processor
    # is nonlinear, so these are fixture-conditioned, not an LTI response.
    peak_mag = peak_phase = 0.0
    worst_freq = 0.0
    supported = 0
    for span in (len(ref), round(.040 * rate)):
        hop = span if span == len(ref) else span // 2
        w = np.ones(span) if span == len(ref) else np.hanning(span)
        rv = np.fft.rfft(np.lib.stride_tricks.sliding_window_view(ref,span)[::hop] * w,axis=-1)
        cv = np.fft.rfft(np.lib.stride_tricks.sliding_window_view(out,span)[::hop] * w,axis=-1)
        # One floor per case and transform size prevents quiet tail frames
        # and spectral nulls from turning insignificant errors into ratios.
        eligible = np.abs(rv) >= np.abs(rv).max() * 10**(-45/20)
        eligible[:,0] = False
        actual = np.abs(cv[eligible])
        refmag = np.abs(rv[eligible])
        gain = np.abs(db(actual/refmag))
        angle = np.abs(np.rad2deg(np.angle(cv[eligible]*np.conj(rv[eligible]))))
        if gain.size:
            if gain.max() > peak_mag:
                peak_mag = float(gain.max())
                worst_freq = float(np.where(eligible)[1][gain.argmax()] * rate / span)
            peak_phase = max(peak_phase,float(angle.max()))
            supported += len(gain)
    return peak_mag,peak_phase,worst_freq,supported

def measure(ref, out, rate, source):
    if ref.shape != out.shape or not np.isfinite(out).all():
        return None
    diff = out - ref
    attack_frames = round(rate * .100)
    length = max(1, round(rate * .001))
    blocks = ref.size // length
    envelope = np.sqrt(np.mean(ref[:blocks*length].reshape(-1,length)**2,axis=1))
    other = np.sqrt(np.mean(out[:blocks*length].reshape(-1,length)**2,axis=1))
    active = envelope >= envelope.max()*10**(-45/20)
    gain, phase, worst_freq, bins = spectral(ref, out, rate)
    def lag(frames):
        x, y = ref[:frames], out[:frames]
        correlation = {n: np.dot(x[4:-4], y[4+n:len(y)-4+n]) for n in range(-4, 5)}
        return max(correlation, key=correlation.get)
    touched = np.flatnonzero(source)
    tail = {}
    if len(touched) and source.size-touched[-1] > round(.2*rate):
        n = round(.050*rate)
        tail = {
            'tailRefDbfs': float(db(rms(ref[-n:]))),
            'tailOutDbfs': float(db(rms(out[-n:]))),
            'tailPeak': float(np.abs(out[-n:]).max()),
        }
    return {
        'peak': float(np.abs(diff).max()), 'errorRms': rms(diff),
        'serDb': float(db(rms(ref)/max(rms(diff),TINY))),
        'first100SerDb': float(db(rms(ref[:attack_frames])/max(rms(diff[:attack_frames]),TINY))),
        'gainDb': float(abs(db(rms(out)/rms(ref)))),
        'envelopeDb': float(np.abs(db(other[active]/envelope[active])).max()),
        'envelopePeakShiftMs': float(abs(other.argmax()-envelope.argmax())),
        'spectralDb': gain, 'phaseDeg': phase, 'spectralWorstHz': worst_freq,
        'spectralBins': bins,
        'lagSamples': lag(len(ref)), 'first100LagSamples': lag(attack_frames),
        'peakOut': float(np.abs(out).max()),
        **tail,
    }

def f32(payload):
    return np.frombuffer(payload,dtype='<f4').astype(np.float64)

def control_signals(ref, rate):
    n = len(ref)
    at = int(np.argmax(np.abs(ref)))
    spike = ref.copy()
    spike[at] += .003
    gain = ref * 1.001
    delay = np.r_[0.,ref[:-1]]
    fractional = .1 * delay + .9 * ref
    attack = ref.copy()
    start = np.flatnonzero(ref)[0]
    attack[start:start+round(.025*rate)] *= 1.01
    nonfinite = ref.copy()
    nonfinite[at] = np.nan
    t = np.arange(n)/rate
    ringing = ref + .0005 * np.sin(2*np.pi*150*t) * ((t > .8) & (t < .98))
    spectrum = np.fft.rfft(ref)
    center = max(1,np.argmax(np.abs(spectrum[1:]))+1)
    spectrum[max(1,center-1):center+2] *= 10**(-.1/20)
    notch = np.fft.irfft(spectrum,n=n)
    return dict(spike=spike,gain=gain,delay=delay,fractional_delay=fractional,
                attack=attack,nonfinite=nonfinite,length=ref[:-1],ringing=ringing,notch=notch)

# Mandatory limits approved in the Accent DSP acceptance specification.
LIMITS = {
    'gainDb': .003, 'envelopeDb': .008, 'spectralDb': .09, 'phaseDeg': .18,
    'tailPeak': 1e-8, 'lagSamples': 0, 'first100LagSamples': 0,
}
FAMILY_LIMITS = {
    '4c': (1e-6, 140), '4e': (1.3e-4, 84), '4m1': (6e-4, 72),
}


def violations(case, scores):
    if scores is None:
        return ['invalid sample count or non-finite output']
    peak, minimum_ser = FAMILY_LIMITS[case.partition('-')[0]]
    failed = [key for key, limit in {**LIMITS, 'peak': peak}.items()
              if key in scores and abs(scores[key]) > limit]
    failed.extend(key for key in ('serDb', 'first100SerDb') if scores[key] < minimum_ser)
    return failed



def load_reference(path):
    if hashlib.sha256(path.read_bytes()).hexdigest() != REFERENCE_SHA256:
        raise ValueError(f"Unexpected reference archive SHA-256: {path}")
    expected = {f"{case}-{suffix}.f32": rate * 4
                for case, rate in CASES.items() for suffix in ("input", "left", "right")}
    with zipfile.ZipFile(path) as archive:
        members = archive.infolist()
        if len(members) != len(expected) or {m.filename: m.file_size for m in members} != expected:
            raise ValueError("Reference archive inventory or sample count mismatch")
        return {member.filename: archive.read(member) for member in members}


def render(executable, source, output):
    output.mkdir()
    env = {**os.environ, "ACCENT_GOLDEN_INPUT_DIR": str(source),
           "ACCENT_GOLDEN_DUMP_DIR": str(output)}
    args = [str(executable.resolve()), "[golden4c],[golden4e],[4m1]"]
    run = subprocess.run(args, env=env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True, errors="replace")
    if run.returncode:
        print(run.stdout, file=sys.stderr)
        raise ValueError(f"Catch2 fixture render exited {run.returncode}")
    return {path.name: path.read_bytes() for path in output.iterdir()}


def check_controls(reference):
    rejected = 0
    for case, rate in CASES.items():
        source = f32(reference[f"{case}-input.f32"])
        for channel in ("left", "right"):
            label = f"{case}-{channel}"
            signal = f32(reference[f"{label}.f32"])
            for name, bad in control_signals(signal, rate).items():
                if not violations(case, measure(signal, bad, rate, source)):
                    raise ValueError(f"{label} accepted the {name} negative control")
                rejected += 1
    print(f"Rejected {rejected} negative controls")


def check_renders(executable, reference):
    with tempfile.TemporaryDirectory(prefix="accent-dsp-") as directory:
        root = Path(directory)
        source = root / "input"
        source.mkdir()
        for name, payload in reference.items():
            if name.endswith("-input.f32"):
                (source / name).write_bytes(payload)
        first = render(executable, source, root / "first")
        second = render(executable, source, root / "second")
    if first.keys() != reference.keys() or second.keys() != reference.keys():
        raise ValueError("Expected exactly 39 input and output buffers on each render")
    differing = [name for name in sorted(first) if first[name] != second[name]]
    if differing:
        raise ValueError(f"Same-build renders are not bit-identical: {', '.join(differing)}")
    print("Both fresh renders are bit-identical across all 39 buffers")
    failures = []
    for case, rate in CASES.items():
        input_name = f"{case}-input.f32"
        if first[input_name] != reference[input_name]:
            failures.append(f"{case}: render input differs from pinned input")
        left, right = f"{case}-left.f32", f"{case}-right.f32"
        if first[left] != first[right]:
            failures.append(f"{case}: dual-mono channels differ")
        source = f32(reference[input_name])
        for name in (left, right):
            if len(first[name]) != len(reference[name]):
                failures.append(f"{name}: output sample count mismatch")
                continue
            scores = measure(f32(reference[name]), f32(first[name]), rate, source)
            failed = violations(case, scores)
            if failed:
                failures.append(f"{name}: {', '.join(failed)}")
            if scores is not None:
                print(f"{name}: " + " ".join(f"{key}={value:.8g}" for key, value in scores.items()))
    if failures:
        raise ValueError("\n".join(failures))
    print("All 26 channel traces satisfy the pinned reference and functional limits")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference", type=Path, required=True)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--executable", type=Path)
    mode.add_argument("--negative-controls", action="store_true")
    args = parser.parse_args()
    try:
        reference = load_reference(args.reference)
        print(f"Verified DSP fixture archive SHA-256 {REFERENCE_SHA256}")
        if args.negative_controls:
            check_controls(reference)
        else:
            check_renders(args.executable, reference)
    except (OSError, ValueError, zipfile.BadZipFile) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
