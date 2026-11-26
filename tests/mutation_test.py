#!/usr/bin/env python3
"""
mutation_test.py — do the tests actually catch bugs?

Each mutant below is a small, deliberate bug in the driver source. For every mutant the script
builds a broken copy of the driver, runs the unit tests and the simulated-HAL driver tests
against it, and expects them to FAIL. A mutant that passes ("survives") shows a gap in the tests.

    make mutation-test        (or: python3 tests/mutation_test.py)

Requires a normal `make` first (it reuses build/VirtualLoopback.driver's Info.plist and
build/test_driver).
"""
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "driver", "src")
BUILT_DRIVER = os.path.join(ROOT, "build", "VirtualLoopback.driver")
TEST_DRIVER = os.path.join(ROOT, "build", "test_driver")

# (description, file, [(original text, replacement), ...])
MUTANTS = [
    ("reads ignore the valid span (stale audio replays)", "loopback_buffer.c", [
        ("const int64_t have0 = want0 > validStart ? want0 : validStart;", "const int64_t have0 = want0;"),
        ("const int64_t have1 = want1 < validEnd   ? want1 : validEnd;", "const int64_t have1 = want1;"),
    ]),
    ("short pauses are not zero-filled", "loopback_buffer.c", [
        ("ring_zero(b, validEnd, (uint32_t)(start - validEnd));", "(void)0;"),
    ]),
    ("ring index uses the wrong mask", "loopback_buffer.c", [
        ("uint32_t index = (uint32_t)((uint64_t)sampleTime & (b->capacity - 1));\n    return",
         "uint32_t index = (uint32_t)((uint64_t)sampleTime & (b->capacity / 2 - 1));\n    return"),
    ]),
    ("StartIO keeps the previous session's audio", "io.c", [
        ("lb_clear(&d->buffer);", "(void)0;"),
    ]),
    ("output volume ignored", "io.c", [
        ("gain_linear(&d->outputGain)", "1.0f"),
    ]),
    ("input volume / mute ignored", "io.c", [
        ("gain_linear(&d->inputGain)", "1.0f"),
    ]),
    ("mute ignored", "gain.c", [
        ("float linear = atomic_load(&g->muted) ? 0.0f : db_to_amplitude(atomic_load(&g->db));",
         "float linear = db_to_amplitude(atomic_load(&g->db));"),
    ]),
    ("linear instead of cubic volume taper", "gain.c", [
        ("60.0f * log10f(scalar)", "20.0f * log10f(scalar)"),
    ]),
    ("clock advances two periods at a time", "clock.c", [
        ("c->periodsElapsed++;", "c->periodsElapsed += 2;"),
    ]),
    ("sample rate changed without asking the host", "device.c", [
        ("return host->RequestDeviceConfigurationChange(host, device_object_id(d, kRoleDevice), (UInt64)rate, NULL);",
         "device_apply_sample_rate(d, rate); return noErr;"),
    ]),
    ("lock held while asking the host (deadlock)", "device.c", [
        ("return host->RequestDeviceConfigurationChange(host, device_object_id(d, kRoleDevice), (UInt64)rate, NULL);",
         "driver_lock(); OSStatus st = host->RequestDeviceConfigurationChange(host, device_object_id(d, kRoleDevice), (UInt64)rate, NULL); driver_unlock(); return st;"),
    ]),
    ("settings never saved", "storage.c", [
        ("host->WriteToStorage(host, key, dict);", "(void)host;"),
    ]),
    ("settings never restored", "plugin.c", [
        ("storage_load_settings(d);", "(void)d;"),
    ]),
    ("UID lookup inverted", "properties.c", [
        ("if (CFEqual(gDriver.devices[i].config.uid, uid)) found", "if (!CFEqual(gDriver.devices[i].config.uid, uid)) found"),
    ]),
]

CFLAGS = ["-std=c11", "-O1", "-fvisibility=hidden", "-mmacosx-version-min=11.0",
          '-DVLB_BUNDLE_ID="io.github.virtual-loopback.driver"']


def run(cmd, timeout=None):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=timeout)


def build_mutant(workdir, src_dir):
    bundle = os.path.join(workdir, "VirtualLoopback.driver")
    shutil.copytree(BUILT_DRIVER, bundle)
    sources = [os.path.join(src_dir, f) for f in sorted(os.listdir(src_dir)) if f.endswith(".c")]
    binary = os.path.join(bundle, "Contents", "MacOS", "VirtualLoopback")
    r = run(["clang", "-arch", "arm64" if os.uname().machine == "arm64" else "x86_64", *CFLAGS, "-bundle",
             "-framework", "CoreAudio", "-framework", "CoreFoundation", "-o", binary, *sources])
    if r.returncode != 0:
        return None, None, r.stdout
    run(["codesign", "--force", "--sign", "-", bundle])

    unit = os.path.join(workdir, "test_loopback_buffer")
    r = run(["clang", *CFLAGS, "-I", src_dir, "-o", unit,
             os.path.join(ROOT, "tests", "test_loopback_buffer.c"), os.path.join(src_dir, "loopback_buffer.c")])
    if r.returncode != 0:
        return None, None, r.stdout
    return bundle, unit, ""


def caught(bundle, unit):
    """True if any test fails (or hangs) against the mutant."""
    for cmd in ([unit], [TEST_DRIVER, bundle]):
        try:
            if run(cmd, timeout=60).returncode != 0:
                return True
        except subprocess.TimeoutExpired:
            return True
    return False


def main():
    if not (os.path.isdir(BUILT_DRIVER) and os.path.exists(TEST_DRIVER)):
        sys.exit("run `make all build/test_driver` first")

    survivors = 0
    for description, filename, edits in MUTANTS:
        with tempfile.TemporaryDirectory() as work:
            src = os.path.join(work, "src")
            shutil.copytree(SRC, src)
            path = os.path.join(src, filename)
            text = open(path).read()
            for old, new in edits:
                if text.count(old) < 1:
                    sys.exit(f"mutant '{description}': pattern not found in {filename}:\n  {old}")
                text = text.replace(old, new, 1)
            open(path, "w").write(text)

            bundle, unit, error = build_mutant(work, src)
            if not bundle:
                print(f"  ?  {description}: mutant does not compile\n{error}")
                survivors += 1
                continue
            if caught(bundle, unit):
                print(f"  ✓  caught    {description}")
            else:
                print(f"  ✗  SURVIVED  {description}")
                survivors += 1

    print(f"\n{len(MUTANTS) - survivors}/{len(MUTANTS)} mutants caught")
    sys.exit(1 if survivors else 0)


if __name__ == "__main__":
    main()
