#!/usr/bin/env python3
"""Copy the parts of Leika (github.com/runeharlyk/SpotMicroESP32-Leika) the UNO Q firmware uses into an Arduino
library, pinned to one upstream commit.

    python3 scripts/sync_leika.py <leika checkout> [--dest firmware/spike/libs/leika]

The checkout must have its nanopb submodule (git submodule update --init). The copy is never edited by hand: change
our side (firmware/.../libs/leika_unoq) or send the fix upstream, then sync again. The script makes only these
mechanical changes, so the copy builds under the UNO Q's Arduino core:

- variant.h is renamed leika_variant.h, and the includes of it rewritten: the core's board variant directory, which
  has its own variant.h, comes first on the include path.
- peripherals/i2c_bus.h and utils/sleep.h are left out: leika_unoq has UNO Q versions with the same interface.

It also generates the nanopb sources for the protobuf schema (needs uv, which fetches protobuf and grpcio-tools)
and copies the nanopb runtime, since App Lab builds the sketch as it is and can't run the generator.
"""

import argparse
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
DEFAULT_DEST = REPO / "firmware" / "spike" / "libs" / "leika"

# Files under esp32/include (and esp32/src for .cpp) that the UNO Q build uses. Add to this list, don't copy by hand.
INCLUDE_FILES = [
    "animation/animation.h",
    "fall_detector.h",
    "gesture_control.h",
    "goal_controller.h",
    "joint_model.h",
    "kinematics.h",
    "message_types.h",
    "motion.h",
    "motion_inbox.h",
    "motion_states/animate_state.h",
    "motion_states/rest_state.h",
    "motion_states/stand_state.h",
    "motion_states/state.h",
    "motion_states/walk_nn_state.h",
    "motion_states/walk_state.h",
    "odometry.h",
    "peripherals/drivers/mpu6050.h",
    "peripherals/drivers/pca9685.h",
    "peripherals/gesture.h",
    "peripherals/imu/imu.h",
    "peripherals/imu/imu_driver.h",
    "peripherals/imu/imu_math.h",
    "peripherals/imu/madgwick.h",
    "peripherals/servo_output.h",
    "utils/critical_damper.h",
    "utils/finite.h",
    "utils/math_utils.h",
    "utils/timing.h",
    "variant.h",
]
SOURCE_FILES = ["motion.cpp"]
PROTOS = ["animation.proto", "api.proto", "filesystem.proto", "message.proto"]
NANOPB_RUNTIME = ["pb.h", "pb_common.h", "pb_common.c", "pb_decode.h", "pb_decode.c", "pb_encode.h", "pb_encode.c"]

RENAMES = {"variant.h": "leika_variant.h"}


def git(checkout: Path, *args: str) -> str:
    return subprocess.run(["git", "-C", str(checkout), *args], check=True, capture_output=True, text=True).stdout.strip()


def rewrite_includes(text: str) -> str:
    for old, new in RENAMES.items():
        text = text.replace(f"#include <{old}>", f"#include <{new}>").replace(f'#include "{old}"', f'#include "{new}"')
    return text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkout", type=Path, help="a Leika checkout at the commit to pin")
    parser.add_argument("--dest", type=Path, default=DEFAULT_DEST, help="the Arduino library to (re)write")
    args = parser.parse_args()

    src_root = args.checkout.resolve()
    include, source = src_root / "esp32" / "include", src_root / "esp32" / "src"
    nanopb = src_root / "submodules" / "nanopb"
    if not (nanopb / "generator" / "nanopb_generator.py").exists():
        sys.exit(f"{nanopb} is empty: run git submodule update --init in the checkout")

    commit = git(src_root, "rev-parse", "HEAD")
    commit_date = git(src_root, "show", "-s", "--format=%cs", "HEAD")
    nanopb_commit = git(nanopb, "rev-parse", "HEAD")

    dest = args.dest.resolve()
    lib_src = dest / "src"
    if dest.exists():
        shutil.rmtree(dest)
    lib_src.mkdir(parents=True)

    for rel in INCLUDE_FILES:
        target = lib_src / RENAMES.get(rel, rel)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(rewrite_includes((include / rel).read_text()))
    for rel in SOURCE_FILES:
        (lib_src / rel).write_text(rewrite_includes((source / rel).read_text()))

    # The schema, its nanopb sources, and the nanopb runtime.
    proto_out = lib_src / "platform_shared"
    proto_out.mkdir()
    with tempfile.TemporaryDirectory() as tmp:
        subprocess.run(
            ["uv", "run", "-q", "--no-project", "--with", "protobuf", "--with", "grpcio-tools", "python",
             str(nanopb / "generator" / "nanopb_generator.py"), "-q", "-I", str(src_root / "platform_shared"),
             "-D", tmp, *[str(src_root / "platform_shared" / p) for p in PROTOS]],
            check=True,
        )
        for generated in sorted(Path(tmp).iterdir()):
            shutil.copy(generated, proto_out / generated.name)
    for name in NANOPB_RUNTIME:
        shutil.copy(nanopb / name, lib_src / name)

    shutil.copy(src_root / "LICENSE.md", dest / "LICENSE.md")
    shutil.copy(nanopb / "LICENSE.txt", dest / "LICENSE-nanopb.txt")
    (dest / "library.properties").write_text(
        "name=leika\n"
        f"version=0.0.0+{commit[:7]}\n"
        "author=Rune Harlyk and the Leika contributors\n"
        "maintainer=spotmicro-arduino-q\n"
        "sentence=Leika's motion code, pinned and copied by scripts/sync_leika.py.\n"
        "paragraph=Do not edit: change leika_unoq or send the fix upstream, then sync again.\n"
        "category=Other\n"
        "url=https://github.com/runeharlyk/SpotMicroESP32-Leika\n"
        "architectures=*\n"
    )
    (dest / "UPSTREAM.md").write_text(
        "# Pinned copy of Leika\n\n"
        "Generated by `scripts/sync_leika.py`; do not edit.\n\n"
        f"- Leika: https://github.com/runeharlyk/SpotMicroESP32-Leika/commit/{commit} ({commit_date}), MIT, `LICENSE.md`\n"
        f"- nanopb: {nanopb_commit}, zlib, `LICENSE-nanopb.txt`\n\n"
        "Changes made by the script: `variant.h` renamed `leika_variant.h` (and its includes), so that it is not\n"
        "shadowed by the board's own `variant.h`; `peripherals/i2c_bus.h` and `utils/sleep.h` left out (leika_unoq\n"
        "has UNO Q versions); nanopb sources generated from `platform_shared/*.proto`.\n"
    )
    print(f"Synced Leika {commit[:7]} ({commit_date}) into {dest.relative_to(REPO) if dest.is_relative_to(REPO) else dest}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
