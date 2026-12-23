#!/usr/bin/env sh
set -eu

# Verifies that configuration values survive the trip through the Qt
# launcher's widgets: load a config, export the merged config, and compare
# representative hardware and host settings.

ROOT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
BUILD_DIR=${WINUAE_BUILD_DIR:-/tmp/winuae_cmake_build}
EXE=${WINUAE_EXE:-"$BUILD_DIR/winuae"}
WORK=$(mktemp -d /tmp/winuae_config_roundtrip.XXXXXX)
trap 'rm -rf "$WORK"' EXIT INT TERM

drive_sound_primary=RoundtripExternalOne
drive_sound_secondary=RoundtripExternalTwo
if [ -n "${WINUAE_QT_EXPECT_DRIVE_SOUND_SETS_DIR:-}" ]; then
    drive_sound_count=0
    for sample in "$WINUAE_QT_EXPECT_DRIVE_SOUND_SETS_DIR"/drive_click_*.wav; do
        [ -f "$sample" ] || continue
        set_name=${sample##*/drive_click_}
        set_name=${set_name%.wav}
        drive_sound_count=$((drive_sound_count + 1))
        if [ "$drive_sound_count" -eq 1 ]; then
            drive_sound_primary=$set_name
        elif [ "$drive_sound_count" -eq 2 ]; then
            drive_sound_secondary=$set_name
            break
        fi
    done
    if [ "$drive_sound_count" -eq 0 ]; then
        echo "error: no drive_click_*.wav sets found in $WINUAE_QT_EXPECT_DRIVE_SOUND_SETS_DIR" >&2
        exit 1
    elif [ "$drive_sound_count" -eq 1 ]; then
        drive_sound_secondary=$drive_sound_primary
    fi
fi

if [ ! -x "$EXE" ]; then
    echo "error: emulator executable not found: $EXE" >&2
    exit 1
fi

config_value() {
    key=$1
    file=$2
    sed -n "s/^${key}=//p" "$file" | head -n 1
}

normalize_bool() {
    case "$1" in
        true|yes|1) echo "true" ;;
        false|no|0|"") echo "false" ;;
        *) echo "$1" ;;
    esac
}

run_case() {
    name=$1
    input=$2
    keys=$3
    absent_keys=${4:-}
    output="$WORK/$name-out.uae"

    env QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}" \
        WINUAE_INI="$WORK/$name.ini" \
        WINUAE_QT_CONFIG_ROUNDTRIP_OUT="$output" \
        "$EXE" -f "$input" >/dev/null 2>&1 || {
            echo "error: $name: emulator exited with failure" >&2
            exit 1
        }
    if [ ! -f "$output" ]; then
        echo "error: $name: no merged config was exported" >&2
        exit 1
    fi

    failed=0
    for key in $keys; do
        in_value=$(config_value "$key" "$input")
        out_value=$(config_value "$key" "$output")
        case "$in_value" in
            true|false|yes|no)
                in_value=$(normalize_bool "$in_value")
                out_value=$(normalize_bool "$out_value")
                ;;
        esac
        if [ "$in_value" != "$out_value" ]; then
            echo "FAIL: $name: $key: '$in_value' became '$out_value'" >&2
            failed=1
        fi
    done
    for key in $absent_keys; do
        if grep -q "^${key}=" "$output"; then
            echo "FAIL: $name: $key was added during roundtrip" >&2
            failed=1
        fi
    done
    if [ "$failed" -ne 0 ]; then
        echo "--- merged config ---" >&2
        cat "$output" >&2
        exit 1
    fi
    echo "ok: $name"
}

# Older Qt launchers could append the keyboard identity after the binding.
cat > "$WORK/early-binding.uae" <<EOF
input.config=1
input.1.keyboard.0.button.35.KEY_35=KEY_SPACE.0
input.1.keyboard.0.friendlyname=Unix Keyboard
input.1.keyboard.0.name=unix.keyboard
input.1.keyboard.0.empty=false
input.1.keyboard.0.disabled=false
EOF
run_case early-binding "$WORK/early-binding.uae" "input.1.keyboard.0.button.35.KEY_35"

cat > "$WORK/a4000.uae" <<EOF
config_description=Roundtrip A4000
cpu_model=68040
fpu_model=68040
cpu_24bit_addressing=false
cpu_compatible=false
cachesize=0
chipset=aga
chipset_compatible=A4000
chipmem_size=4
fastmem_size=8
z3mem_size=64
megachipmem_size=32
mbresmem_size=16
floppy0=$WORK/boot.adf
nr_floppies=2
floppy0soundext=$drive_sound_primary
floppy0sound=-1
floppy1sound=-1
floppy1soundext=$drive_sound_secondary
floppy2sound=1
floppy2soundext=STALE
floppy3sound=0
floppy3soundext=STALE
unix.gfx_shader=scale2x
EOF

run_case a4000 "$WORK/a4000.uae" \
    "cpu_model fpu_model cpu_24bit_addressing cachesize chipset chipmem_size fastmem_size z3mem_size megachipmem_size mbresmem_size floppy0 nr_floppies floppy0sound floppy0soundext floppy1sound floppy1soundext floppy2sound floppy3sound unix.gfx_shader" \
    "floppy2soundext floppy3soundext"

cat > "$WORK/missing-sound.uae" <<EOF
config_description=Roundtrip missing drive sound
floppy0sound=-1
floppy0soundext=CustomMissingSet
EOF

run_case missing-sound "$WORK/missing-sound.uae" \
    "floppy0sound floppy0soundext"

cat > "$WORK/a500.uae" <<EOF
config_description=Roundtrip A500
cpu_model=68000
cpu_24bit_addressing=true
cpu_compatible=true
chipset=ocs
chipmem_size=1
bogomem_size=2
fastmem_size=2
cpu_memory_cycle_exact=true
EOF

run_case a500 "$WORK/a500.uae" \
    "cpu_model cpu_24bit_addressing cpu_compatible chipset chipmem_size bogomem_size fastmem_size cpu_memory_cycle_exact"

cat > "$WORK/a3000.uae" <<EOF
config_description=Roundtrip A3000
cpu_model=68030
fpu_model=68882
mmu_model=68030
cpu_24bit_addressing=false
chipset=ecs
chipmem_size=2
bogomem_size=4
z3mem_size=128
EOF

run_case a3000 "$WORK/a3000.uae" \
    "cpu_model fpu_model mmu_model cpu_24bit_addressing chipset chipmem_size bogomem_size z3mem_size"

cat > "$WORK/a4091.uae" <<EOF
config_description=Roundtrip A4091
quickstart=A4000,1
chipset_compatible=A4000
a4091_rom_file=rea4091.rom
hardfile2=rw,:/tmp/disk.hdf,0,0,0,512,0,,scsi0_a4091
uaehf1=cd2,ro,:,0,0,0,2048,0,,scsi2_a4091
cdimage2=/tmp/cd.iso
EOF

run_case a4091 "$WORK/a4091.uae" \
    "a4091_rom_file hardfile2 uaehf1 cdimage2" \
    "uaescsimode unix.uaescsimode"

# Blanking defaults on for most autoscale modes (not "integer"); an
# explicit value must win.
cat > "$WORK/filter-blanking.uae" <<EOF
config_description=Roundtrip filter blanking
gfx_filter_autoscale=manual
gfx_filter_blanking=0
gfx_filter_autoscale_lace=scale
gfx_filter_blanking_lace=1
EOF

run_case filter-blanking "$WORK/filter-blanking.uae" \
    "gfx_filter_autoscale gfx_filter_blanking gfx_filter_autoscale_lace gfx_filter_blanking_lace" \
    "gfx_filter_blanking_rtg"

cat > "$WORK/filter-blanking-default.uae" <<EOF
config_description=Roundtrip filter blanking default
gfx_filter_autoscale=standard
gfx_filter_autoscale_lace=integer
EOF

run_case filter-blanking-default "$WORK/filter-blanking-default.uae" \
    "gfx_filter_autoscale gfx_filter_autoscale_lace"
output="$WORK/filter-blanking-default-out.uae"
if [ "$(config_value gfx_filter_blanking "$output")" != "1" ] ||
    [ "$(config_value gfx_filter_blanking_lace "$output")" != "0" ]; then
    echo "FAIL: filter-blanking-default: autoscale did not set the blanking default" >&2
    cat "$output" >&2
    exit 1
fi

# The aspect ratio correction settings of the Filter page.
cat > "$WORK/filter-aspect.uae" <<EOF
config_description=Roundtrip filter aspect
gfx_ntscpixels=false
gfx_ntscpixelspal=true
gfx_filter_autoscale=scale
gfx_filter_aspect_ratio=16:9
gfx_filter_keep_aspect=tv_pal
gfx_filter_autoscale_lace=integer_auto
gfx_filter_aspect_ratio_lace=-1:-1
gfx_filter_keep_aspect_lace=vga
EOF

run_case filter-aspect "$WORK/filter-aspect.uae" \
    "gfx_ntscpixels gfx_ntscpixelspal gfx_filter_autoscale gfx_filter_aspect_ratio gfx_filter_keep_aspect gfx_filter_autoscale_lace gfx_filter_aspect_ratio_lace gfx_filter_keep_aspect_lace"

# A config saved by WinUAE for Windows: win32.* settings that mean the same
# here are shown as unix.*, host device settings are not, and the win32.*
# lines are kept for Windows.
cat > "$WORK/win32-keys.uae" <<EOF
config_description=Roundtrip win32 keys
win32.rtg_vblank=50
win32.soundcard=3
EOF

run_case win32-keys "$WORK/win32-keys.uae" \
    "win32.rtg_vblank win32.soundcard"
output="$WORK/win32-keys-out.uae"
if [ "$(config_value unix.rtg_vblank "$output")" != "50" ] ||
    [ "$(config_value unix.soundcard "$output")" = "3" ]; then
    echo "FAIL: win32-keys: win32.* settings were not mapped as expected" >&2
    cat "$output" >&2
    exit 1
fi

# Portable settings use the same table in the core and launcher. Later
# host-prefix aliases win, while foreign device selection stays untouched.
cat > "$WORK/portable-host.uae" <<EOF
config_description=Portable host settings
win32.recording_width=320
unix.recording_width=640
unix.recording_height=200
win32.recording_height=480
win32.screenshot_mult_width=3x
win32.screenshot_mult_height=2x
unix.active_priority=1
win32.active_priority=-1
win32.inactive_priority=0
win32.iconified_priority=-2
win32.inactive_input=4
win32.iconified_input=0
win32.middle_mouse=true
win32.cpu_idle=150
win32.midiout_device_name=Foreign MIDI port
win32.serial_port=COM7
EOF
run_case portable-host "$WORK/portable-host.uae" \
    "win32.recording_width unix.recording_width unix.recording_height win32.recording_height win32.screenshot_mult_width win32.screenshot_mult_height win32.cpu_idle win32.midiout_device_name win32.serial_port"
output="$WORK/portable-host-out.uae"
for expected in active_priority=-1 inactive_priority=0 iconified_priority=-2 \
    inactive_input=4 iconified_input=0 middle_mouse=true; do
    key=${expected%%=*}
    value=${expected#*=}
    if [ "$(config_value "unix.$key" "$output")" != "$value" ]; then
        echo "FAIL: portable-host: unix.$key did not retain $value" >&2
        exit 1
    fi
done

if ! awk '/^win32.active_priority=/{foreign=NR}
    /^unix.active_priority=/{native=NR}
    END{exit !(native > foreign)}' "$output"; then
    echo "FAIL: portable-host: native edits must follow foreign aliases" >&2
    exit 1
fi

# Parsing flags must free the original allocation, not the cursor advanced
# by the integer parser. This configuration used to abort before Qt opened.
cat > "$WORK/mount-flags.uae" <<EOF
hardfile2=ro,:/tmp/mount-flags.hdf,0,0,0,512,0,,scsi0_a4091,flags=0x4,lock
EOF
run_case mount-flags "$WORK/mount-flags.uae" "hardfile2"
# Check defaults produced by Quickstart itself, rather than putting the
# expected hardware values into the input as explicit overrides.
run_preset() {
    name=$1
    preset=$2
    expected=$3
    input="$WORK/$name.uae"
    cat > "$input" <<EOF
quickstart=$preset
clipboard_sharing=true
unix.nvram_path=$WORK/nvram
sound_frequency=44100
EOF
    run_case "$name" "$input" \
        "quickstart clipboard_sharing unix.nvram_path sound_frequency" "cpu_type"
    output="$WORK/$name-out.uae"
    for setting in $expected; do
        key=${setting%%=*}
        value=${setting#*=}
        actual=$(config_value "$key" "$output")
        if [ "$actual" != "$value" ]; then
            echo "FAIL: $name: $key: expected '$value', got '$actual'" >&2
            exit 1
        fi
    done
}

run_preset quickstart-a1000 "A1000,2" \
    "cpu_model=68000 chipmem_size=0 chipset_compatible=A1000"
run_preset quickstart-a500-ecs "A500,2" \
    "chipset=ecs_agnus chipmem_size=2 bogomem_size=0"
run_preset quickstart-blizzard "A1200,2" \
    "cpu_model=68030 cpu_multiplier=5 cpuboard_type=Blizzard1230IV cpuboardmem1_size=32"
run_preset quickstart-a3000 "A3000,2" \
    "cpu_model=68030 a3000mem_size=8 sound_output=normal"
run_preset quickstart-cd32 "CD32,0" \
    "cpu_model=68020 nr_floppies=0 floppy0type=-1"

cat > "$WORK/quickstart-overrides.uae" <<EOF
quickstart=A1200,2
cpu_multiplier=8
cpuboardmem1_size=64
chipmem_size=4
EOF
run_case quickstart-overrides "$WORK/quickstart-overrides.uae" \
    "cpu_multiplier cpuboardmem1_size chipmem_size"

cat > "$WORK/environment-rom.uae" <<EOF
config_description=Environment ROM override
EOF
WINUAE_KICKSTART_ROM="$WORK/custom.rom" \
    run_case environment-rom "$WORK/environment-rom.uae" "config_description"
if [ "$(config_value kickstart_rom_file "$WORK/environment-rom-out.uae")" != "$WORK/custom.rom" ]; then
    echo "FAIL: environment-rom: ROM override was replaced by the default preset" >&2
    exit 1
fi

echo "winuae config roundtrip smoke passed"
